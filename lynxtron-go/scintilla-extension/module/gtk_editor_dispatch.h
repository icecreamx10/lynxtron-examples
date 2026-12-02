// Copyright 2026 The Lynxtron Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#pragma once
#include <glib.h>
#include <algorithm>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
namespace extension {
struct GtkEditorTask;
struct GtkEditorHost {
  std::mutex mutex;
  bool closing = false;
  std::vector<std::shared_ptr<GtkEditorTask>> pending;
  std::vector<std::function<void()>> on_close_ui;
};
struct GtkEditorTask {
  std::function<void()> fn;
  std::shared_ptr<GtkEditorHost> host;
  std::mutex mutex;
  std::condition_variable done;
  GSource* source = nullptr;
  bool finished = false;
};
inline void FinishGtkEditorTask(const std::shared_ptr<GtkEditorTask>& task) {
  std::lock_guard<std::mutex> lock(task->mutex);
  task->finished = true;
  task->done.notify_one();
}
// GTK calls are always run on its host thread. Tasks are heap-owned via
// shared_ptr so completion signaling can never race stack unwinding. View
// disposal drains queued calls before joining the BTS runtime; later calls are
// rejected instead of waiting on a stopped UI loop.
inline bool InvokeGtkEditorUI(std::function<void()> fn,
                              const std::shared_ptr<GtkEditorHost>& host,
                              std::thread::id ui_thread) {
  if (!host) return false;
  if (std::this_thread::get_id() == ui_thread) {
    {
      std::lock_guard<std::mutex> host_lock(host->mutex);
      if (host->closing) return false;
    }
    fn();
    return true;
  }
  auto task = std::make_shared<GtkEditorTask>();
  task->fn = std::move(fn);
  task->host = host;
  std::unique_lock<std::mutex> lock(task->mutex);
  auto* source = g_timeout_source_new(0);
  task->source = source;
  auto* holder = new std::shared_ptr<GtkEditorTask>(task);
  g_source_set_callback(
      source,
      +[](gpointer data) -> gboolean {
        auto task = *static_cast<std::shared_ptr<GtkEditorTask>*>(data);
        bool run = false;
        {
          std::lock_guard<std::mutex> host_lock(task->host->mutex);
          auto& pending = task->host->pending;
          auto it = std::find(pending.begin(), pending.end(), task);
          if (it != pending.end()) {
            pending.erase(it);
            run = true;
          }
        }
        if (run) {
          task->fn();
          FinishGtkEditorTask(task);
        }
        return G_SOURCE_REMOVE;
      },
      holder,
      +[](gpointer data) {
        delete static_cast<std::shared_ptr<GtkEditorTask>*>(data);
      });
  {
    std::lock_guard<std::mutex> host_lock(host->mutex);
    if (host->closing) {
      g_source_unref(source);
      return false;
    }
    host->pending.push_back(task);
    // Attach, not invoke_full: invocation can run inline on a worker.
    g_source_attach(source, g_main_context_default());
  }
  g_source_unref(source);
  task->done.wait(lock, [&] { return task->finished; });
  return true;
}
inline void DrainAndCloseGtkEditorUI(const std::shared_ptr<GtkEditorHost>& host) {
  if (!host) return;
  std::vector<std::shared_ptr<GtkEditorTask>> pending;
  std::vector<std::function<void()>> on_close;
  {
    std::lock_guard<std::mutex> lock(host->mutex);
    host->closing = true;
    pending.swap(host->pending);
    on_close.swap(host->on_close_ui);
  }
  // Destroy all queued GSources BEFORE executing callbacks so nested GLib
  // iterations inside a callback cannot re-enter a later task.
  for (const auto& task : pending) {
    if (task->source) {
      g_source_destroy(task->source);
      task->source = nullptr;
    }
  }
  // The widgets still exist here. Complete already requested reads/writes on
  // the UI thread, rather than returning fabricated empty document contents.
  for (const auto& task : pending) {
    task->fn();
    FinishGtkEditorTask(task);
  }
  // Detach and disconnect any GTK editor widgets still owned by this host so
  // off-thread ~ScintillaView() destructors cannot leak widgets or leave
  // dangling signal callbacks.
  for (auto& cleanup : on_close) {
    if (cleanup) cleanup();
  }
}
}  // namespace extension
