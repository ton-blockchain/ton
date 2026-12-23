#include "td/actor/ActorStats.h"
#include "td/actor/TestScheduler.h"
#include "td/actor/coro_utils.h"
#include "td/utils/tests.h"

namespace td::actor {
namespace {

TEST(TestScheduler, BasicActorStartUp) {
  static bool started = false;
  started = false;

  struct MyActor : Actor {
    void start_up() override {
      started = true;
    }
  };

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    create_actor<MyActor>("test").release();
    co_await ts.wait_sync_work();
    EXPECT(started);
    co_return {};
  });
}

TEST(TestScheduler, AlarmWithVirtualTime) {
  static bool alarm_fired = false;
  alarm_fired = false;

  struct TimedActor : Actor {
    void start_up() override {
      alarm_timestamp() = Timestamp::in(5.0);
    }
    void alarm() override {
      alarm_fired = true;
    }
  };

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    create_actor<TimedActor>("timed").release();
    co_await ts.wait_sync_work();

    EXPECT(!alarm_fired);
    EXPECT_EQ(ts.next_timeout(), Timestamp::in(5.0));

    ts.advance_time(5.0);
    co_await ts.wait_sync_work();

    EXPECT(alarm_fired);
    co_return {};
  });
}

TEST(TestScheduler, TimeFrozenDuringWork) {
  static double time_at_alarm = 0;
  time_at_alarm = 0;

  struct MyActor : Actor {
    void start_up() override {
      alarm_timestamp() = Timestamp::in(1.0);
    }
    void alarm() override {
      time_at_alarm = Time::now();
    }
  };

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    double t0 = Time::now();
    create_actor<MyActor>("test").release();
    co_await ts.wait_sync_work();

    EXPECT_EQ(Time::now(), t0);

    ts.advance_time(1.0);
    double t1 = Time::now();
    co_await ts.wait_sync_work();

    EXPECT_EQ(time_at_alarm, t1);
    EXPECT_EQ(Time::now(), t1);

    co_return {};
  });
}

TEST(TestScheduler, RepeatingAlarm) {
  static int alarm_count = 0;
  alarm_count = 0;

  struct RepeatingActor : Actor {
    void start_up() override {
      alarm_timestamp() = Timestamp::in(1.0);
    }
    void alarm() override {
      alarm_count++;
      if (alarm_count < 5) {
        alarm_timestamp() = Timestamp::in(1.0);
      }
    }
  };

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    create_actor<RepeatingActor>("repeater").release();
    co_await ts.wait_sync_work();

    for (int i = 0; i < 5; i++) {
      EXPECT_EQ(alarm_count, i);
      EXPECT_EQ(ts.next_timeout(), Timestamp::in(1.0));
      ts.advance_time_to(*ts.next_timeout());
      co_await ts.wait_sync_work();
    }

    EXPECT_EQ(alarm_count, 5);
    co_return {};
  });
}

TEST(TestScheduler, SendClosure) {
  static int value = 0;
  value = 0;

  struct Worker : Actor {
    void set_value(int v) {
      value = v;
    }
  };

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    auto worker = create_actor<Worker>("worker");
    co_await ts.wait_sync_work();

    send_closure(worker, &Worker::set_value, 42);
    co_await ts.wait_sync_work();

    EXPECT_EQ(value, 42);
    co_return {};
  });
}

TEST(TestScheduler, AskDispatch) {
  struct Worker : Actor {
    Task<int> double_value(int value) {
      co_return value * 2;
    }
  };

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    // Match the control coroutine's poll context so the idle worker can run inline.
    auto worker = create_actor<Worker>(ActorOptions().with_name("worker").with_poll());
    co_await ts.wait_sync_work();

    auto immediate = ask_immediate(worker, &Worker::double_value, 8);
    EXPECT(immediate.await_ready());
    auto immediate_result = co_await std::move(immediate).wrap();
    EXPECT_EQ(immediate_result.ok(), 16);

    auto delayed = ask(worker, &Worker::double_value, 8);
    EXPECT(!delayed.await_ready());
    auto delayed_result = co_await std::move(delayed).wrap();
    EXPECT_EQ(delayed_result.ok(), 16);
    co_return {};
  });
}

TEST(TestScheduler, CoroSleep) {
  static bool woke_up = false;
  woke_up = false;

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    auto sleeper = [&]() -> Task<Unit> {
      co_await coro_sleep(Timestamp::in(3.0));
      woke_up = true;
      co_return {};
    }();
    auto started = std::move(sleeper).start();

    co_await ts.wait_sync_work();
    EXPECT(!woke_up);
    EXPECT_EQ(ts.next_timeout(), Timestamp::in(3.0));

    ts.advance_time(3.0);
    co_await ts.wait_sync_work();
    EXPECT(woke_up);

    co_return {};
  });
}

TEST(TestScheduler, MultipleActorsInteracting) {
  static int pong_count = 0;
  pong_count = 0;

  struct Ponger : Actor {
    void pong() {
      pong_count++;
    }
  };

  struct Pinger : Actor {
    ActorId<Ponger> ponger_;
    int remaining_;

    Pinger(ActorId<Ponger> ponger, int count) : ponger_(ponger), remaining_(count) {
    }

    void start_up() override {
      fire();
    }
    void alarm() override {
      fire();
    }
    void fire() {
      if (remaining_-- > 0) {
        send_closure(ponger_, &Ponger::pong);
        alarm_timestamp() = Timestamp::in(1.0);
      }
    }
  };

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    auto ponger = create_actor<Ponger>("ponger");
    create_actor<Pinger>("pinger", ponger.get(), 3).release();
    ponger.release();

    co_await ts.wait_sync_work();
    EXPECT_EQ(pong_count, 1);

    for (int i = 2; i <= 3; i++) {
      ts.advance_time_to(ts.next_timeout().value());
      co_await ts.wait_sync_work();
      EXPECT_EQ(pong_count, i);
    }

    co_return {};
  });
}

TEST(TestScheduler, NextTimeoutInfinity) {
  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    EXPECT_EQ(ts.next_timeout(), std::nullopt);

    struct IdleActor : Actor {
      void start_up() override {
      }
    };
    create_actor<IdleActor>("idle").release();
    co_await ts.wait_sync_work();

    EXPECT_EQ(ts.next_timeout(), std::nullopt);
    co_return {};
  });
}

TEST(TestScheduler, ActorStopAndTearDown) {
  static bool torn_down = false;
  torn_down = false;

  struct MyActor : Actor {
    void start_up() override {
      stop();
    }
    void tear_down() override {
      torn_down = true;
    }
  };

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    create_actor<MyActor>("self-stopper").release();
    co_await ts.wait_sync_work();
    EXPECT(torn_down);
    co_return {};
  });
}

TEST(TestScheduler, AdvanceTimePrecise) {
  static bool alarm_a = false;
  static bool alarm_b = false;
  alarm_a = alarm_b = false;

  struct ActorA : Actor {
    void start_up() override {
      alarm_timestamp() = Timestamp::in(2.0);
    }
    void alarm() override {
      alarm_a = true;
    }
  };
  struct ActorB : Actor {
    void start_up() override {
      alarm_timestamp() = Timestamp::in(5.0);
    }
    void alarm() override {
      alarm_b = true;
    }
  };

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    create_actor<ActorA>("a").release();
    create_actor<ActorB>("b").release();
    co_await ts.wait_sync_work();

    EXPECT(!alarm_a);
    EXPECT(!alarm_b);
    EXPECT_EQ(ts.next_timeout(), Timestamp::in(2.0));

    ts.advance_time(2.0);
    co_await ts.wait_sync_work();
    EXPECT(alarm_a);
    EXPECT(!alarm_b);

    EXPECT_EQ(ts.next_timeout(), Timestamp::in(3.0));

    ts.advance_time(3.0);
    co_await ts.wait_sync_work();
    EXPECT(alarm_b);

    co_return {};
  });
}

TEST(TestScheduler, CleanupDrainsPendingAlarms) {
  static int iterations = 0;
  iterations = 0;

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    auto looper = []() -> Task<> {
      for (int i = 0; i < 5; i++) {
        iterations++;
        co_await coro_sleep(Timestamp::in(1.0));
      }
      co_return {};
    };
    std::move(looper()).start().detach();

    co_await ts.wait_sync_work();
    EXPECT_EQ(iterations, 1);

    co_return {};
  });

  EXPECT_EQ(iterations, 5);
}

TEST(TestScheduler, CleanupDrainsPendingAlarmsWithActor) {
  static int iterations = 0;
  iterations = 0;

  TestScheduler ts;
  ts.run([&]() -> Task<Unit> {
    struct ActorB : Actor {};

    struct LoopActor : Actor {
      void start_up() {
        run().start().detach();
      }

      Task<> run() {
        auto dummy = create_actor<ActorB>("dummy");

        for (int i = 0; i < 5; i++) {
          iterations++;
          co_await coro_sleep(Timestamp::in(1.0));
        }
        co_return {};
      };
    };

    auto actor = create_actor<LoopActor>("looper");

    co_await ts.wait_sync_work();
    EXPECT_EQ(iterations, 1);

    co_return {};
  });
}

TEST(TestScheduler, CleanupDrainsCpuQueue) {
  static bool started;
  started = false;

  struct MyActor : Actor {
    void start_up() override {
      started = true;
    }
  };

  TestScheduler ts;
  ts.run([]() -> Task<> {
    create_actor<MyActor>("dummy").release();
    co_return {};
  });
  EXPECT(started);
}

TEST(TestScheduler, CpuBeforeAlarms) {
  static std::vector<int> events;
  events.clear();

  struct MyActor : Actor {
    double timeout;
    int event;

    MyActor(double t, int e) : timeout(t), event(e) {
    }

    void start_up() override {
      alarm_timestamp() = td::Timestamp::in(timeout);
    }

    void alarm() override {
      events.push_back(event);
      yield();
    }

    void wake_up() override {
      events.push_back(event + 1);
    }
  };

  TestScheduler ts;
  ts.run([&]() -> Task<> {
    create_actor<MyActor>("dummy1", 1, 0).release();
    create_actor<MyActor>("dummy1", 2, 2).release();
    co_await ts.wait_sync_work();
    ts.advance_time(3);
    co_return {};
  });
  EXPECT_EQ(events, (std::vector<int>{0, 1, 2, 3}));
}

TEST(TestScheduler, ActorStatsWorksWithoutSchedulerGroup) {
  struct IoActor final : Actor {
    void start_up() override {
      stop();
    }
  };

  auto was_debug_enabled = core::need_debug();
  core::set_debug(true);

  TestScheduler scheduler;
  scheduler.run([&]() -> Task<> {
    auto stats = create_actor<ActorStats>("actor stats");
    create_actor<IoActor>(ActorOptions().with_name("io actor").with_poll()).release();
    co_await scheduler.wait_sync_work();
    auto text = co_await ask(stats, &ActorStats::prepare_stats);
    EXPECT(text.find("ACTORS STATS") != std::string::npos);
    EXPECT(text.find("ActorStats") != std::string::npos);
    auto raw = core::ActorTypeStatManager::get_stats(1);
    auto coroutine = raw.stats.find(typeid(core::CoroutineResume));
    EXPECT(coroutine != raw.stats.end());
    if (coroutine != raw.stats.end()) {
      EXPECT_EQ(coroutine->second.executing, 1);
    }
    EXPECT(raw.stats.contains(typeid(IoActor)));
    EXPECT(raw.by_worker[static_cast<size_t>(core::WorkerKind::Io)].messages > 0);
    EXPECT(raw.by_worker[static_cast<size_t>(core::WorkerKind::Cpu)].messages > 0);
    co_return {};
  });

  core::set_debug(was_debug_enabled);
}

}  // namespace
}  // namespace td::actor
