// Copyright 2026 The Lynxtron Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#include "module/gtk_editor_dispatch.h"
#include <atomic>
#include <chrono>

using namespace extension;
static bool Queued(const std::shared_ptr<GtkEditorHost>& host) {
  std::lock_guard<std::mutex> lock(host->mutex);
  return !host->pending.empty();
}
static void WaitQueued(const std::shared_ptr<GtkEditorHost>& host) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!Queued(host)) {
    g_assert_true(std::chrono::steady_clock::now() < deadline);
    std::this_thread::yield();
  }
}
int main() {
  const auto ui = std::this_thread::get_id();
  for (int round = 0; round < 100; ++round) {
    auto host = std::make_shared<GtkEditorHost>();
    int document = 0;
    std::thread worker([&] {
      g_assert_true(InvokeGtkEditorUI([&] { document = 42; }, host, ui));
      // A disposed host rejects late calls; it must not fabricate an empty
      // document or queue another call that can block runtime shutdown.
      g_assert_false(InvokeGtkEditorUI([&] { document = 0; }, host, ui));
    });
    WaitQueued(host);
    // Deliberately never iterate GLib before closing: the regression was UI
    // disposal waiting for BTS while BTS waited for this queued GTK call.
    DrainAndCloseGtkEditorUI(host);
    worker.join();
    g_assert_cmpint(document, ==, 42);
    g_assert_false(Queued(host));
    while (g_main_context_iteration(nullptr, false)) {}
  }
  auto closing = std::make_shared<GtkEditorHost>();
  auto surviving = std::make_shared<GtkEditorHost>();
  std::atomic<bool> completed{false};
  std::thread other([&] {
    g_assert_true(InvokeGtkEditorUI([&] { completed = true; }, surviving, ui));
  });
  WaitQueued(surviving);
  DrainAndCloseGtkEditorUI(closing);
  g_assert_false(completed.load());
  while (!completed) g_main_context_iteration(nullptr, true);
  other.join();
  DrainAndCloseGtkEditorUI(surviving);
  // UI-thread calls must also be rejected once a host is closed.
  int after_close = 0;
  g_assert_false(InvokeGtkEditorUI([&] { after_close = 1; }, surviving, ui));
  g_assert_cmpint(after_close, ==, 0);
  // Multiple queued tasks with nested GLib iteration during drain must not
  // double-run or corrupt pending queues.
  auto multi = std::make_shared<GtkEditorHost>();
  std::atomic<int> runs{0};
  std::thread w1([&] {
    g_assert_true(InvokeGtkEditorUI([&] {
      runs.fetch_add(1);
      while (g_main_context_iteration(nullptr, false)) {}
    }, multi, ui));
  });
  std::thread w2([&] {
    g_assert_true(InvokeGtkEditorUI([&] { runs.fetch_add(1); }, multi, ui));
  });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (true) {
    {
      std::lock_guard<std::mutex> lock(multi->mutex);
      if (multi->pending.size() == 2) break;
    }
    g_assert_true(std::chrono::steady_clock::now() < deadline);
    std::this_thread::yield();
  }
  bool close_hook_ran = false;
  {
    std::lock_guard<std::mutex> lock(multi->mutex);
    multi->on_close_ui.push_back([&] { close_hook_ran = true; });
  }
  DrainAndCloseGtkEditorUI(multi);
  w1.join();
  w2.join();
  g_assert_cmpint(runs.load(), ==, 2);
  g_assert_true(close_hook_ran);
  g_print("GTK_EDITOR_DISPATCH queued-close=PASS rounds=100 late-rejection=PASS host-isolation=PASS reentrant-drain=PASS\n");
}
