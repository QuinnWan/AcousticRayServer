#include "OceanEnvironment.h"
#include "SimulationBehavior.h"
#include "SimulationCore.h"
#include "SimulationModels.h"
#include "SimulationPersistence.h"
#include "TerrainReader.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
namespace fs = std::filesystem;
// 报告推演断言失败。
void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}
#include "ModelFixtures.h"
using namespace simulation;
// 提取引擎状态摘要供确定性比较。
std::string signature(const Engine &engine) {
  std::string text;
  for (const auto &record : engine.journal())
    text += std::to_string(record.event.at) + ":" + record.event.type + ":" +
            record.event.entity + ":" + std::to_string(record.event.sequence) +
            ";";
  return text;
}
// 验证事件排序、行为、检查点和模型适配。
int main() {
  auto dir = fs::temp_directory_path() /
             ("simulation-tests-" +
              std::to_string(
                  std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    fs::create_directories(dir);
    oceanFixture(dir / "china_seas_00.nc", 1500);
    terrainFixture(dir / "terrain.tif");
    auto ocean = std::make_shared<OceanEnvironment>(dir.string());
    auto terrain =
        std::make_shared<TerrainReader>((dir / "terrain.tif").string());
    Engine engine(42);
    Entity alpha;
    alpha.id = "alpha";
    alpha.position = {.5, .5, 100};
    alpha.eastMetersPerSecond = 1;
    engine.addEntity(alpha);
    Entity beta = alpha;
    beta.id = "beta";
    beta.eastMetersPerSecond = 0;
    engine.addEntity(beta);
    auto motion = std::make_shared<MotionModel>(1000000);
    auto observation = std::make_shared<OceanObservationModel>(ocean, 0);
    auto acoustic =
        std::make_shared<AcousticObservationModel>(ocean, terrain, 0);
    auto state = std::make_shared<StateMachine>();
    state->transition("idle", "start", "survey");
    auto behavior = std::make_shared<BehaviorModel>();
    auto observed = std::make_shared<Action>([](BehaviorFrame &f) {
      return f.entity.observations.count("sound_speed_mps") ? Status::Success
                                                            : Status::Running;
    });
    auto start = std::make_shared<Action>([](BehaviorFrame &f) {
      if (f.entity.mode == "survey")
        return Status::Success;
      Event event;
      event.at = f.now;
      event.priority = 4;
      event.type = "mode_request";
      event.entity = f.entity.id;
      event.text = "start";
      f.commands.emit(event);
      return Status::Success;
    });
    behavior->bind("alpha",
                   std::make_shared<Sequence>(
                       "startup", std::vector<std::shared_ptr<BehaviorNode>>{
                                      observed, start}));
    engine.attach("motion", motion);
    engine.attach("observe_ocean", observation);
    engine.attach("observe_acoustic", acoustic);
    engine.attach("behavior", behavior);
    engine.attach("mode_request", state);
    engine.periodic("motion", "alpha", 1000000, 1000000, 0);
    engine.periodic("observe_ocean", "alpha", 0, 2000000, 0);
    engine.periodic("behavior", "alpha", 0, 1000000, 1);
    Event request;
    request.at = 0;
    request.priority = 2;
    request.type = "observe_acoustic";
    request.entity = "alpha";
    request.numbers["range_m"] = 500;
    engine.schedule(request);
    engine.runUntil(2000000);
    require(engine.now() == 2000000, "Advance simulation time");
    require(engine.world().at("alpha").mode == "survey",
            "Behavior-to-state-machine transition");
    require(engine.world().at("alpha").observations.at("sound_speed_mps") ==
                1500,
            "Ocean model observation");
    require(engine.world().at("alpha").observations.at(
                "relative_ray_density_sum") > 0,
            "Acoustic adapter observation");
    require(engine.world().at("alpha").position.longitude > .5,
            "Motion model update");
    require(engine.world().at("beta").position.longitude == .5,
            "Entity isolation");
    auto first = engine.journal();
    require(first.size() >= 5 && first[0].event.type == "observe_ocean" &&
                first[1].event.type == "behavior" &&
                first[2].event.type == "observe_acoustic" &&
                first[3].event.type == "mode_request",
            "Deterministic same-time ordering");
    auto saved = engine.checkpoint();
    auto checkpointFile = dir / "run.checkpoint";
    saveCheckpoint(checkpointFile, saved, "scenario-42");
    engine.pause();
    engine.runUntil(4000000);
    require(engine.now() == 2000000, "Pause blocks advancement");
    engine.resume();
    engine.runUntil(4000000);
    auto expectedSignature = signature(engine);
    auto expectedWorld = engine.world();
    engine.restore(saved);
    engine.runUntil(4000000);
    require(signature(engine) == expectedSignature,
            "Restore and replay event order");
    require(engine.world().at("alpha").position.longitude ==
                expectedWorld.at("alpha").position.longitude,
            "Restore and replay state");
    Engine resumed(999);
    resumed.attach("motion", motion);
    resumed.attach("observe_ocean", observation);
    resumed.attach("observe_acoustic", acoustic);
    resumed.attach("behavior", behavior);
    resumed.attach("mode_request", state);
    resumed.restore(loadCheckpoint(checkpointFile, "scenario-42"));
    require(resumed.journalCount() == saved.journalSize &&
                resumed.journal().empty(),
            "Fresh process retains global event count without old snapshots");
    resumed.runUntil(4000000);
    require(resumed.world().at("alpha").position.longitude ==
                expectedWorld.at("alpha").position.longitude &&
                resumed.world().at("alpha").mode == expectedWorld.at("alpha").mode,
            "Disk checkpoint resumes deterministic world state");
    std::string suffix;
    for (size_t i = saved.journalSize; i < engine.journal().size(); ++i)
      suffix += std::to_string(engine.journal()[i].event.at) + ":" +
                engine.journal()[i].event.type + ":" +
                engine.journal()[i].event.entity + ":" +
                std::to_string(engine.journal()[i].event.sequence) + ";";
    require(signature(resumed) == suffix &&
                resumed.journalCount() == engine.journalCount(),
            "Disk checkpoint resumes exact event sequence");
    bool identityRejected = false;
    try {
      loadCheckpoint(checkpointFile, "another-scenario");
    } catch (const std::invalid_argument &) {
      identityRejected = true;
    }
    require(identityRejected, "Mismatched scenario rejects checkpoint");
    auto drainedCount = resumed.journal().size();
    resumed.drainJournal();
    require(resumed.journal().empty() &&
                resumed.journalCount() == saved.journalSize + drainedCount,
            "Event journal can be released without losing total count");
    Engine repeated(42);
    repeated.addEntity(alpha);
    repeated.attach("observe_ocean", observation);
    repeated.periodic("observe_ocean", "alpha", 0, 2000000);
    repeated.runUntil(4000000);
    require(repeated.world().at("alpha").observations.at("sound_speed_mps") ==
                1500,
            "Fresh deterministic run");
    StateMachine hierarchical;
    hierarchical.transition("survey", "finish", "idle");
    Engine nested(9);
    Entity nestedEntity = alpha;
    nestedEntity.mode = "survey.sampling";
    nested.addEntity(nestedEntity);
    nested.attach("mode_request", std::make_shared<StateMachine>(hierarchical));
    Event finish;
    finish.at = 0;
    finish.type = "mode_request";
    finish.entity = "alpha";
    finish.text = "finish";
    nested.schedule(finish);
    nested.step();
    require(nested.world().at("alpha").mode == "idle",
            "Hierarchical parent-state transition");
    Engine invalid(7);
    invalid.addEntity(alpha);
    invalid.attach("mode_request", state);
    Event bad;
    bad.at = 10;
    bad.type = "mode_request";
    bad.entity = "alpha";
    bad.text = "unknown";
    invalid.schedule(bad);
    bool rejected = false;
    try {
      invalid.step();
    } catch (const std::invalid_argument &) {
      rejected = true;
    }
    require(rejected && invalid.now() == 0 &&
                invalid.world().at("alpha").mode == "idle",
            "Failed event rolls back state and clock");
    class RandomModel : public Model {
    public:
      // 从引擎随机流生成观测值，用于检查检查点可复现性。
      void handle(const Event &event, const World &, Context &context,
                  Commands &out) override {
        double sample = double(context.random() % 1000000);
        out.change(event.entity,
                   [sample](Entity &e) { e.blackboard["sample"] = sample; });
      }
    };
    Engine randomEngine(123);
    randomEngine.addEntity(alpha);
    randomEngine.attach("random", std::make_shared<RandomModel>());
    auto initial = randomEngine.checkpoint();
    Event draw;
    draw.at = 3;
    draw.type = "random";
    draw.entity = "alpha";
    randomEngine.schedule(draw);
    randomEngine.step();
    auto firstDraw = randomEngine.world().at("alpha").blackboard.at("sample");
    randomEngine.restore(initial);
    randomEngine.schedule(draw);
    randomEngine.step();
    require(randomEngine.world().at("alpha").blackboard.at("sample") ==
                firstDraw,
            "Checkpoint restores random stream");
    class InvalidEmission : public Model {
    public:
      // 故意发出非法事件，用于检查事务失败后的回滚。
      void handle(const Event &event, const World &, Context &,
                  Commands &out) override {
        out.change(event.entity, [](Entity &e) { e.mode = "changed"; });
        Event invalid;
        invalid.at = -1;
        invalid.type = "invalid";
        out.emit(invalid);
      }
    };
    Engine atomic(5);
    atomic.addEntity(alpha);
    atomic.attach("invalid_emission", std::make_shared<InvalidEmission>());
    Event trigger;
    trigger.at = 0;
    trigger.type = "invalid_emission";
    trigger.entity = "alpha";
    atomic.schedule(trigger);
    bool failedEmission = false;
    try {
      atomic.step();
    } catch (const std::invalid_argument &) {
      failedEmission = true;
    }
    require(failedEmission && atomic.world().at("alpha").mode == "idle" &&
                atomic.journal().empty(),
            "Invalid emitted event rolls back state commit");
    class InterruptingModel : public Model {
    public:
      // 在第二个事件的模型执行中模拟外部中断，检查当前事件回滚。
      InterruptingModel(std::atomic<bool> &signal, bool &armed)
          : signal_(signal), armed_(armed) {}
      // 消费随机数并安排变更，中断时由引擎恢复随机流和事件队列。
      void handle(const Event &event, const World &, Context &context,
                  Commands &out) override {
        auto sample = double(context.random() % 1000000);
        out.change(event.entity, [sample](Entity &entity) {
          entity.blackboard["sample"] = sample;
        });
        if (event.text == "second" && armed_)
          signal_ = true;
        context.checkInterruption();
      }
    private:
      std::atomic<bool> &signal_;
      bool &armed_;
    };
    std::atomic<bool> interruption{false};
    bool armed = true;
    auto interrupting = std::make_shared<InterruptingModel>(interruption, armed);
    Engine interrupted(73);
    interrupted.addEntity(alpha);
    interrupted.attach("draw", interrupting);
    Event firstEvent;
    firstEvent.at = 0;
    firstEvent.type = "draw";
    firstEvent.entity = "alpha";
    firstEvent.text = "first";
    interrupted.schedule(firstEvent);
    Event secondEvent = firstEvent;
    secondEvent.text = "second";
    interrupted.schedule(secondEvent);
    bool wasInterrupted = false;
    try {
      interrupted.runUntil(1, [&] { return interruption.load(); });
    } catch (const SimulationInterrupted &) {
      wasInterrupted = true;
    }
    require(wasInterrupted && interrupted.now() == 0 &&
                interrupted.journalCount() == 1 &&
                interrupted.nextEventTime() == 0,
            "Interruption keeps completed same-time prefix and pending event");
    auto interruptedFile = dir / "interrupted.checkpoint";
    saveCheckpoint(interruptedFile, interrupted.checkpoint(), "interrupt-test");
    armed = false;
    interruption = false;
    Engine comparison(73);
    comparison.addEntity(alpha);
    comparison.attach("draw", interrupting);
    comparison.schedule(firstEvent);
    comparison.schedule(secondEvent);
    comparison.runUntil(1);
    Engine continued(0);
    continued.attach("draw", interrupting);
    continued.restore(loadCheckpoint(interruptedFile, "interrupt-test"));
    continued.runUntil(1);
    require(continued.journalCount() == comparison.journalCount() &&
                continued.world().at("alpha").blackboard.at("sample") ==
                    comparison.world().at("alpha").blackboard.at("sample") &&
                continued.checkpoint().random == comparison.checkpoint().random,
            "Interrupted checkpoint resumes with deterministic state");
    fs::remove_all(dir);
    std::cout << "Simulation first-phase validation passed\n";
    return 0;
  } catch (const std::exception &e) {
    fs::remove_all(dir);
    std::cerr << "FAIL: " << e.what() << "\n";
    return 1;
  }
}
