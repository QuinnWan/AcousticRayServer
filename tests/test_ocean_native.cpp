#include "HttpServerConfig.h"
#include "OceanRoutes.h"
#include <cpl_json.h>
#include <netcdf.h>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <thread>
#include <vector>

namespace fs=std::filesystem;
// 报告海洋数据测试断言失败。
void require(bool condition,const std::string &message) { if(!condition) throw std::runtime_error(message); }
struct TestServer {
    httplib::Server server; int port; std::thread thread;
    // 在测试线程内启动海洋 HTTP 服务。
    explicit TestServer(const std::string &directory) {
        const char *old=std::getenv("OCEAN_DATA_DIR"); std::string previous=old?old:""; bool existed=old;
        setenv("OCEAN_DATA_DIR",directory.c_str(),1); configureHttpServer(server); registerOceanRoutes(server);
        if(existed) setenv("OCEAN_DATA_DIR",previous.c_str(),1); else unsetenv("OCEAN_DATA_DIR");
        port=server.bind_to_any_port("127.0.0.1"); require(port>0,"Bind test server");
        thread=std::thread([this]{server.listen_after_bind();});
        while(!server.is_running()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // 停止服务并回收测试线程。
    ~TestServer() {server.stop();if(thread.joinable()) thread.join();}
};
// 按协议解码响应中的浮点值。
float f32(const std::string &body,size_t offset) {
    require(offset+4<=body.size(),"Float read bounds"); uint32_t bits=0;
    for(int i=0;i<4;++i) bits|=uint32_t(static_cast<unsigned char>(body[offset+i]))<<(8*i);
    float value;std::memcpy(&value,&bits,4);return value;
}
// 按协议解码响应中的 16 位整数。
uint16_t u16(const std::string &body,size_t offset) {
    require(offset+2<=body.size(),"Uint16 read bounds");
    return static_cast<unsigned char>(body[offset])|(uint16_t(static_cast<unsigned char>(body[offset+1]))<<8);
}
// 解析 HTTP 响应的 JSON 对象。
CPLJSONObject json(const httplib::Result &response) {
    require(bool(response),"HTTP transport"); CPLJSONDocument doc;
    require(doc.LoadMemory(response->body),"JSON response");return doc.GetRoot();
}
// 构造海洋查询的默认参数。
httplib::Params query(const std::string &label="温度",const std::string &date="annual") {
    return {{"type",label},{"date",date},{"lng_min","120.5"},{"lng_max","121.5"},
        {"lat_min","18.5"},{"lat_max","19.5"},{"lng_count","2"},{"lat_count","2"}};
}
// 检查 NetCDF 测试数据写入结果。
void nc(int code) {require(code==NC_NOERR,nc_strerror(code));}
// 创建测试用海洋数据集。
void fixture(const fs::path &path) {
    int id;nc(nc_create(path.string().c_str(),NC_CLOBBER|NC_NETCDF4,&id));
    int dims[3], coords[3];const char *names[]={"depth","lat","lon"};
    for(int i=0;i<3;++i) {nc(nc_def_dim(id,names[i],i==0?3:2,&dims[i]));nc(nc_def_var(id,names[i],NC_DOUBLE,1,&dims[i],&coords[i]));}
    const char *fields[]={"temperature","salinity","density","sound_speed"};int vars[4];float fill=-9999;
    for(int i=0;i<4;++i){nc(nc_def_var(id,fields[i],NC_FLOAT,3,dims,&vars[i]));nc(nc_put_att_float(id,vars[i],"_FillValue",NC_FLOAT,1,&fill));}
    nc(nc_enddef(id));double depths[]={0,100,500},axis[]={0,1};
    nc(nc_put_var_double(id,coords[0],depths));nc(nc_put_var_double(id,coords[1],axis));nc(nc_put_var_double(id,coords[2],axis));
    float values[]={10,20,30,-9999,40,50,60,70,80,90,100,110};
    for(int i=0;i<4;++i) nc(nc_put_var_float(id,vars[i],values));
    nc(nc_close(id));
}
// 验证原生海洋接口的数值、错误和并发行为。
int main() {
    fs::path temporary=fs::temp_directory_path()/("ocean-native-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        TestServer running(OCEAN_TEST_DATA_DIR);httplib::Client client("127.0.0.1",running.port);client.set_read_timeout(30);
        const httplib::Headers browserHeaders={{"Origin","http://localhost:8082"}, {"Authorization","test-token"}, {"uuid","test-session"}};
        auto preflight=client.Options("/environ/list", {
            {"Origin","http://localhost:8082"}, {"Access-Control-Request-Method","GET"},
            {"Access-Control-Request-Headers","authorization,uuid"}});
        require(preflight && preflight->status==204,"Browser preflight status");
        require(preflight->get_header_value_count("Access-Control-Allow-Origin")==1,"Single preflight origin header");
        std::string allowed=preflight->get_header_value("Access-Control-Allow-Headers");
        require(allowed.find("Authorization")!=std::string::npos && allowed.find("uuid")!=std::string::npos,"Frontend authentication headers allowed");
        auto browserList=client.Get("/environ/list",browserHeaders);
        require(browserList && browserList->status==200 && browserList->get_header_value_count("Access-Control-Allow-Origin")==1,"Authenticated browser list CORS");
        auto tree=client.Get("/environ/list");auto root=json(tree);require(tree->status==200 && root.GetInteger("code")==200,"List status");
        auto items=root.GetArray("data");require(items.Size()==4,"Four scalar categories");
        for(int field=0;field<items.Size();++field) {
            auto item=items[field];require(item.GetInteger("dim")==1,"Scalar dim");auto children=item.GetArray("children");require(children.Size()==13,"13 installed periods");
            require(children[0].GetString("label")=="1月" && children[12].GetString("label")=="annual","Frontend date ordering");
            for(int period=0;period<children.Size();++period) {
                auto result=client.Get("/environ/queryArea_v2",query(item.GetString("label"),children[period].GetString("label")),{});
                require(result && result->status==200,"52 type/period HTTP queries");const auto &body=result->body;
                int nx=f32(body,24),ny=f32(body,28),nz=f32(body,32),mapping=f32(body,40);
                require(body.size()==44+mapping*4+nx*ny*nz*2 && mapping==2048,"Binary protocol length");
                require(f32(body,0)==120.5 && f32(body,12)==19.5,"Bounding header");
                require(result->get_header_value("Access-Control-Allow-Origin")=="http://localhost:8082" && result->get_header_value_count("Access-Control-Allow-Origin")==1,"Single CORS origin");
                float previous=0;for(int i=0;i<mapping;++i){float v=f32(body,44+i*4);require(v>=previous && v>0 && v<40,"Nonuniform depth mapping");previous=v;}
            }
        }
        auto result=client.Get("/environ/queryArea_v2",query(),{});require(result && result->status==200,"Annual query");
        // Independent check against the actual NC value at an exact source grid point.
        int id,var;nc(nc_open((fs::path(OCEAN_TEST_DATA_DIR)/"china_seas_00.nc").string().c_str(),NC_NOWRITE,&id));
        nc(nc_inq_varid(id,"temperature",&var));size_t index[]={0,18,15};float original;nc(nc_get_var1_float(id,var,index,&original));nc(nc_close(id));
        auto &body=result->body;float lo=f32(body,20),hi=f32(body,16);int mapping=f32(body,40);
        double restored=lo+u16(body,44+mapping*4)/65535.0*(hi-lo);
        require(std::abs(restored-original)<(hi-lo)/65535+0.0001,"Original scientific value preserved");
        for(auto entry:std::vector<std::pair<std::string,std::string>>{{"date","20260230"},{"date","13月"},{"type","bad"},{"lng_min","nan"},{"lat_max","inf"},{"lng_count","1"},{"max_depth","0"}}) {
            auto p=query();p.erase(entry.first);p.emplace(entry);auto error=client.Get("/environ/queryArea_v2",p,{});
            require(error && error->status==400 && json(error).GetInteger("code")==400,"Invalid input rejected");
        }
        auto duplicate=query();duplicate.emplace("type","盐度");auto dup=client.Get("/environ/queryArea_v2",duplicate,{});require(dup && dup->status==400,"Duplicate params");
        auto outside=query();outside.erase("lng_min");outside.emplace("lng_min","100");auto out=client.Get("/environ/queryArea_v2",outside,{});require(out && out->status==422,"Outside dataset");
        std::vector<std::future<int>> requests;
        for(int i=0;i<4;++i) requests.push_back(std::async(std::launch::async,[&]{httplib::Client c("127.0.0.1",running.port);auto r=c.Get("/environ/queryArea_v2",query(),{});return r?r->status:0;}));
        for(auto &r:requests){int status=r.get();require(status==200 || status==503,"Bounded concurrent queries");}
        fs::create_directories(temporary);fixture(temporary/"china_seas_02.nc");
        {
            TestServer subset(temporary.string());httplib::Client c("127.0.0.1",subset.port);
            auto list=c.Get("/environ/list");auto dates=json(list).GetArray("data")[0].GetArray("children");
            require(dates.Size()==1 && dates[0].GetString("label")=="2月","Only installed periods listed");
            httplib::Params p={{"type","温度"},{"date","2月"},{"lng_min","0"},{"lng_max","1"},{"lat_min","0"},{"lat_max","1"},{"lng_count","3"},{"lat_count","3"},{"max_depth","700"}};
            auto r=c.Get("/environ/queryArea_v2",p,{});require(r && r->status==200,"Fixture interpolation");
            int m=f32(r->body,40),nz=f32(r->body,32);size_t start=44+m*4;
            require(u16(r->body,start)>0,"Exact valid corner beside missing corner");
            require(u16(r->body,start+4*2)==0,"Do not fill missing corner by partial interpolation");
            for(int i=0;i<9;++i) require(u16(r->body,start+((nz-1)*9+i)*2)==0,"Depth beyond observations stays missing");
            auto missing=c.Get("/environ/queryArea_v2",query(),{});require(missing && missing->status==404,"Missing period");
        }
        {
            TestServer missing((temporary/"empty").string());httplib::Client c("127.0.0.1",missing.port);auto r=c.Get("/environ/list");require(r && r->status==503,"No installed data");
        }
        fs::remove_all(temporary);std::cout<<"Native ocean tests passed: 52 field/period queries, scientific values, binary protocol, missing values, dates, errors, concurrency"<<std::endl;return 0;
    } catch(const std::exception &error){fs::remove_all(temporary);std::cerr<<"FAIL: "<<error.what()<<std::endl;return 1;}
}
