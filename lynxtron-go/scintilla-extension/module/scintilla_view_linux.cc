// Copyright 2026 The Lynxtron Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#include <gtk/gtk.h>
// Include the GTK4 Scintilla headers BEFORE document_load.h so SCINTILLA_H
// resolves from GTK4_SCINTILLA_ROOT (matching libgtk4scintilla.so) rather than
// the vendored macOS/Windows Scintilla checkout.
#include <Scintilla.h>
#include <ScintillaWidget.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "lynx_view.h"
#include "module/document_load.h"
#include "module/gtk_editor_dispatch.h"
#include "module/scintilla_view.h"

namespace extension {
namespace {
std::mutex hosts_mutex;
std::thread::id gtk_editor_thread;
std::map<lynx_view_t*, std::shared_ptr<GtkEditorHost>> hosts;

std::shared_ptr<GtkEditorHost> FindHost(lynx_view_t* view) {
  std::lock_guard<std::mutex> lock(hosts_mutex);
  auto it = hosts.find(view);
  return it == hosts.end() ? nullptr : it->second;
}

std::thread::id GetEditorThread() {
  std::lock_guard<std::mutex> lock(hosts_mutex);
  return gtk_editor_thread;
}

bool UI(std::function<void()> fn, const std::shared_ptr<GtkEditorHost>& host) {
  return InvokeGtkEditorUI(std::move(fn), host, GetEditorThread());
}

GtkWidget* Widget(void* ptr) { return static_cast<GtkWidget*>(ptr); }

sptr_t SendDirect(void* ptr, unsigned msg, uptr_t w = 0, sptr_t l = 0) {
  return ptr ? scintilla_send_message(SCINTILLA(Widget(ptr)), msg, w, l) : 0;
}

sptr_t Send(const std::shared_ptr<GtkEditorHost>& host, void* ptr,
            unsigned msg, uptr_t w = 0, sptr_t l = 0) {
  sptr_t result = 0;
  UI([&] { result = SendDirect(ptr, msg, w, l); }, host);
  return result;
}

void DetachAndUnrefWidget(void*& widget_ptr, void* signal_owner) {
  auto* widget = Widget(widget_ptr);
  if (!widget) return;
  widget_ptr = nullptr;
  g_signal_handlers_disconnect_by_data(widget, signal_owner);
  if (auto* parent = gtk_widget_get_parent(widget)) {
    if (GTK_IS_FIXED(parent)) {
      gtk_fixed_remove(GTK_FIXED(parent), widget);
    } else {
      gtk_widget_unparent(widget);
    }
  }
  g_object_unref(widget);
}
}  // namespace

void InitializeGtkEditorThread(lynx_view_t* view) {
  const auto current = std::this_thread::get_id();
  std::lock_guard<std::mutex> lock(hosts_mutex);
  if (gtk_editor_thread == std::thread::id()) {
    gtk_editor_thread = current;
  } else if (gtk_editor_thread != current) {
    g_warning("Scintilla GTK host thread changed unexpectedly");
    return;
  }
  hosts.emplace(view, std::make_shared<GtkEditorHost>());
}

void CloseGtkEditorHost(lynx_view_t* view) {
  std::shared_ptr<GtkEditorHost> host;
  {
    std::lock_guard<std::mutex> lock(hosts_mutex);
    if (gtk_editor_thread != std::thread::id() &&
        std::this_thread::get_id() != gtk_editor_thread) {
      g_warning("GTK host disposal called off its UI thread");
      return;
    }
    auto it = hosts.find(view);
    if (it == hosts.end()) return;
    host = it->second;
    hosts.erase(it);
  }
  ScintillaRegistry::Get().UnregisterGtkHost(view);
  DrainAndCloseGtkEditorUI(host);
}

bool ScintillaView::OnGtkUI(std::function<void()> fn) {
  return UI(std::move(fn), gtk_host_);
}

ScintillaView::ScintillaView(lynx_view_t* view)
    : lynx_view_(view), gtk_host_(FindHost(view)) {
  if (!gtk_host_) {
    g_warning("Scintilla GTK host is not initialized for view %p",
              static_cast<void*>(view));
    return;
  }
  const bool created = OnGtkUI([&] {
    auto* widget = scintilla_new();
    if (!widget) return;
    g_object_ref_sink(widget);
    cocoa_view_ = widget;
    // A ported widget's internal children must not pick pointer events
    // outside its assigned editor rectangle (toolbars and adjacent panes).
    gtk_widget_set_overflow(widget, GTK_OVERFLOW_HIDDEN);
    gtk_widget_set_halign(widget, GTK_ALIGN_START);
    gtk_widget_set_valign(widget, GTK_ALIGN_START);
    g_signal_connect(
        widget, "sci-notify",
        G_CALLBACK(+[](ScintillaObject*, int, SCNotification* n, gpointer data) {
          auto* self = static_cast<ScintillaView*>(data);
          if (!n) return;
          if (n->nmhdr.code == SCN_MODIFIED &&
              (n->modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) {
            self->OnContentModified();
          }
          if (n->nmhdr.code == SCN_FOCUSIN) self->OnFocusGained();
          if (n->nmhdr.code == SCN_DWELLSTART)
            self->OnDwellStart(n->position, n->x, n->y);
          if (n->nmhdr.code == SCN_DWELLEND) self->OnDwellEnd();
          if (n->nmhdr.code == SCN_ZOOM) self->ApplyLineSpacing();
        }),
        this);
    SendDirect(widget, SCI_SETCODEPAGE, SC_CP_UTF8);
    SendDirect(widget, SCI_SETMOUSEDWELLTIME, 600);
    SendDirect(widget, SCI_SETTABWIDTH, 4);
    SendDirect(widget, SCI_SETMARGINTYPEN, 0, SC_MARGIN_NUMBER);
    SendDirect(widget, SCI_SETMARGINWIDTHN, 0, 50);
    SendDirect(widget, SCI_SETSCROLLWIDTHTRACKING, 1);
    SendDirect(widget, SCI_SETSCROLLWIDTH, 1);
    SendDirect(widget, SCI_SETMODEVENTMASK,
               SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT);
    // Register UI-thread cleanup with the host so closing the host detaches and
    // disconnects this widget even if ~ScintillaView() later runs off-thread.
    auto weak_host = std::weak_ptr<GtkEditorHost>(gtk_host_);
    std::lock_guard<std::mutex> lock(gtk_host_->mutex);
    if (!gtk_host_->closing) {
      gtk_host_->on_close_ui.push_back(
          [this] { DetachAndUnrefWidget(cocoa_view_, this); });
    }
  });
  if (created && cocoa_view_) {
    ApplyTheme(true, 14);
  }
}

ScintillaView::~ScintillaView() {
  if (!editor_id_.empty()) ScintillaRegistry::Get().Unregister(editor_id_, this);
  OnGtkUI([&] { DetachAndUnrefWidget(cocoa_view_, this); });
}

void ScintillaView::OnPropertiesChanged(const lynx::pub::LynxValue& attrs,
                                        const lynx::pub::LynxValue&) {
  if (attrs.HasProperty("editor-id")) {
    auto id = attrs.GetProperty("editor-id").StdString();
    if (id != editor_id_) {
      if (!editor_id_.empty())
        ScintillaRegistry::Get().Unregister(editor_id_, this);
      editor_id_ = id;
      ScintillaRegistry::Get().Register(id, this);
    }
  }
  if (attrs.HasProperty("suppressed")) {
    auto v = attrs.GetProperty("suppressed").StdString();
    if (v != "false" && v != "0") {
      DetachFromWindow();
    } else if (detached_by_host_.load(std::memory_order_relaxed)) {
      AttachToWindow();
    }
  }
  bool dark = theme_dark_;
  int size = font_size_pt_;
  if (attrs.HasProperty("theme-dark")) {
    auto v = attrs.GetProperty("theme-dark").StdString();
    dark = v != "false" && v != "0";
  }
  if (attrs.HasProperty("font-size")) {
    int n = std::atoi(attrs.GetProperty("font-size").StdString().c_str());
    if (n >= 6 && n <= 64) size = n;
  }
  if (attrs.HasProperty("theme-dark") || attrs.HasProperty("font-size")) {
    ApplyTheme(dark, size);
  }
  if (attrs.HasProperty("content")) {
    auto text = attrs.GetProperty("content").StdString();
    SetContent(text.data(), text.size());
  }
}

void ScintillaView::OnLayoutChanged(float x, float y, float w, float h, float) {
  RecordLayoutRect(x, y, w, h);
  if (detached_by_host_.load(std::memory_order_relaxed)) return;
  OnGtkUI([&] {
    if (detached_by_host_.load(std::memory_order_relaxed)) return;
    auto* widget = Widget(cocoa_view_);
    if (!widget) return;
    auto* parent =
        static_cast<GtkWidget*>(lynx_view_get_native_window(lynx_view_));
    if (!parent || !GTK_IS_FIXED(parent)) {
      g_warning("Scintilla requires the Lynx GTK4 native hosting plane");
      return;
    }
    if (gtk_widget_get_parent(widget) != parent) {
      if (auto* old = gtk_widget_get_parent(widget)) {
        if (GTK_IS_FIXED(old)) {
          gtk_fixed_remove(GTK_FIXED(old), widget);
        } else {
          gtk_widget_unparent(widget);
        }
      }
      gtk_fixed_put(GTK_FIXED(parent), widget, x, y);
    } else {
      gtk_fixed_move(GTK_FIXED(parent), widget, x, y);
    }
    gtk_widget_set_size_request(widget, std::max(1, int(std::ceil(w))),
                                std::max(1, int(std::ceil(h))));
    gtk_widget_set_visible(widget, w > 0 && h > 0);
  });
}

void ScintillaView::OnMotionEvent(native_view_motion_event_t*) {
  /* GTK owns native input. */
}

void ScintillaView::SetContent(const char* data, size_t length) {
  std::string text(data ? data : "", data ? length : 0);
  OnGtkUI([&] {
    if (!cocoa_view_) return;
    LoadEditorDocument(text, [this](unsigned message, uptr_t w, sptr_t l) {
      return SendDirect(cocoa_view_, message, w, l);
    });
  });
}

bool ScintillaView::TryGetContent(std::string* text) {
  if (!text) return false;
  bool ok = false;
  OnGtkUI([&] {
    if (!cocoa_view_) return;
    const auto length = SendDirect(cocoa_view_, SCI_GETLENGTH);
    if (length < 0) return;
    text->resize(static_cast<size_t>(length) + 1);
    SendDirect(cocoa_view_, SCI_GETTEXT, text->size(),
               reinterpret_cast<sptr_t>(text->data()));
    text->resize(static_cast<size_t>(length));
    ok = true;
  });
  return ok;
}

std::string ScintillaView::GetContent() {
  std::string text;
  TryGetContent(&text);
  return text;
}

void ScintillaView::ApplyStyles(int start, const char* styles, size_t length) {
  if (!styles || length == 0 || start < 0) return;
  std::string bytes(styles, length);
  OnGtkUI([&] {
    if (!cocoa_view_) return;
    const auto doc_length = SendDirect(cocoa_view_, SCI_GETTEXTLENGTH);
    if (doc_length <= 0 || start >= doc_length) return;
    const size_t clamped =
        std::min(bytes.size(), static_cast<size_t>(doc_length - start));
    if (clamped == 0) return;
    SendDirect(cocoa_view_, SCI_STARTSTYLING, start);
    SendDirect(cocoa_view_, SCI_SETSTYLINGEX, clamped,
               reinterpret_cast<sptr_t>(bytes.data()));
  });
}

void ScintillaView::ApplyLineSpacing() {
  OnGtkUI([&] {
    if (!cocoa_view_) return;
    const int zoom = static_cast<int>(SendDirect(cocoa_view_, SCI_GETZOOM));
    const int effective_pt = std::max(6, font_size_pt_ + zoom);
    const int extra = std::max(1, effective_pt / 5);
    SendDirect(cocoa_view_, SCI_SETEXTRAASCENT, extra);
    SendDirect(cocoa_view_, SCI_SETEXTRADESCENT, extra);
  });
}

int ScintillaView::GetZoom() {
  return static_cast<int>(Send(gtk_host_, cocoa_view_, SCI_GETZOOM));
}

void ScintillaView::ResetZoom() {
  OnGtkUI([&] {
    if (!cocoa_view_) return;
    SendDirect(cocoa_view_, SCI_SETZOOM, 0);
    const int extra = std::max(1, font_size_pt_ / 5);
    SendDirect(cocoa_view_, SCI_SETEXTRAASCENT, extra);
    SendDirect(cocoa_view_, SCI_SETEXTRADESCENT, extra);
  });
}

void ScintillaView::SetIndicators(
    const std::vector<std::tuple<int, int, int>>& ranges) {
  OnGtkUI([&] {
    if (!cocoa_view_) return;
    const auto length = SendDirect(cocoa_view_, SCI_GETLENGTH);
    for (int i = 8; i < 11; ++i) {
      SendDirect(cocoa_view_, SCI_SETINDICATORCURRENT, i);
      SendDirect(cocoa_view_, SCI_INDICATORCLEARRANGE, 0, length);
    }
    for (auto [start, range_len, style] : ranges) {
      if (start < 0 || range_len <= 0 || style < 0 || style > 2) continue;
      SendDirect(cocoa_view_, SCI_SETINDICATORCURRENT, 8 + style);
      SendDirect(cocoa_view_, SCI_INDICATORFILLRANGE, start, range_len);
    }
  });
}

void ScintillaView::ClearIndicators() {
  OnGtkUI([&] {
    if (!cocoa_view_) return;
    const auto length = SendDirect(cocoa_view_, SCI_GETLENGTH);
    for (int i = 8; i < 11; ++i) {
      SendDirect(cocoa_view_, SCI_SETINDICATORCURRENT, i);
      SendDirect(cocoa_view_, SCI_INDICATORCLEARRANGE, 0, length);
    }
  });
}

void ScintillaView::UpdateLayoutPosition(float x, float y) {
  std::lock_guard<std::mutex> lock(dwell_mutex_);
  layout_left_ = x;
  layout_top_ = y;
}

void ScintillaView::RecordLayoutRect(float x, float y, float w, float h) {
  std::lock_guard<std::mutex> lock(dwell_mutex_);
  layout_left_ = x;
  layout_top_ = y;
  last_layout_w_ = w;
  last_layout_h_ = h;
}

void ScintillaView::OnDwellStart(int pos, int x, int y) {
  std::lock_guard<std::mutex> lock(dwell_mutex_);
  dwell_info_ = {true, pos, layout_left_ + x, layout_top_ + y};
}

void ScintillaView::OnDwellEnd() {
  std::lock_guard<std::mutex> lock(dwell_mutex_);
  dwell_info_ = {false, -1, 0, 0};
}

ScintillaView::DwellInfo ScintillaView::GetDwellInfo() const {
  std::lock_guard<std::mutex> lock(dwell_mutex_);
  return dwell_info_;
}

bool ScintillaView::ShowCalltip(int pos, const std::string& text) {
  bool active = false;
  OnGtkUI([&] {
    if (!cocoa_view_) return;
    SendDirect(cocoa_view_, SCI_CALLTIPSHOW, pos,
               reinterpret_cast<sptr_t>(text.c_str()));
    active = SendDirect(cocoa_view_, SCI_CALLTIPACTIVE) != 0;
  });
  return active;
}

void ScintillaView::HideCalltip() {
  Send(gtk_host_, cocoa_view_, SCI_CALLTIPCANCEL);
}

void ScintillaView::GotoLine(int line) {
  Send(gtk_host_, cocoa_view_, SCI_GOTOLINE, std::max(0, line));
}

void ScintillaView::SetSelection(int anchor, int caret) {
  Send(gtk_host_, cocoa_view_, SCI_SETSEL, anchor, caret);
}

void ScintillaView::ScrollCaret() {
  Send(gtk_host_, cocoa_view_, SCI_SCROLLCARET);
}

void ScintillaView::FocusEditor() {
  OnGtkUI([&] {
    if (auto* widget = Widget(cocoa_view_)) {
      gtk_widget_grab_focus(widget);
    }
  });
}

void ScintillaView::RepositionForParentMove() {
  /* GTK handles parent movement. */
}

void ScintillaView::HideForParentTransition() { DetachFromWindow(); }

bool ScintillaView::ShouldStayHiddenForParentTransition() const {
  return detached_by_host_.load(std::memory_order_relaxed);
}

void ScintillaView::DetachFromWindow() {
  detached_by_host_.store(true, std::memory_order_relaxed);
  OnGtkUI([&] {
    auto* widget = Widget(cocoa_view_);
    if (!widget) return;
    SendDirect(widget, SCI_CALLTIPCANCEL);
    if (auto* parent = gtk_widget_get_parent(widget)) {
      if (GTK_IS_FIXED(parent)) {
        gtk_fixed_remove(GTK_FIXED(parent), widget);
      } else {
        gtk_widget_unparent(widget);
      }
    }
  });
}

void ScintillaView::AttachToWindow() {
  detached_by_host_.store(false, std::memory_order_relaxed);
  float x, y, w, h;
  {
    std::lock_guard<std::mutex> lock(dwell_mutex_);
    x = layout_left_;
    y = layout_top_;
    w = last_layout_w_;
    h = last_layout_h_;
  }
  OnLayoutChanged(x, y, w, h, 1);
}

void ScintillaView::ApplyTheme(bool dark, int size) {
  OnGtkUI([&] {
    // Theme state shares GTK's thread affinity with the widget.
    theme_dark_ = dark;
    font_size_pt_ = std::clamp(size, 6, 64);
    auto* widget = cocoa_view_;
    if (!widget) return;
    // Scintilla uses BGR color values.
    const int bg = dark ? 0x2f2522 : 0xffffff;
    const int fg = dark ? 0xd4d4d4 : 0x202020;
    const int line_num_bg = dark ? 0x2b221f : 0xf5f5f5;
    const int line_num_fg = dark ? 0x858585 : 0x767676;
    SendDirect(widget, SCI_STYLESETFORE, STYLE_DEFAULT, fg);
    SendDirect(widget, SCI_STYLESETBACK, STYLE_DEFAULT, bg);
    SendDirect(widget, SCI_STYLESETFONT, STYLE_DEFAULT,
               reinterpret_cast<sptr_t>("monospace"));
    SendDirect(widget, SCI_STYLESETSIZE, STYLE_DEFAULT, font_size_pt_);
    SendDirect(widget, SCI_STYLECLEARALL);
    SendDirect(widget, SCI_STYLESETFORE, STYLE_LINENUMBER, line_num_fg);
    SendDirect(widget, SCI_STYLESETBACK, STYLE_LINENUMBER, line_num_bg);
    // Match src/app/syntax.ts: keyword=1, string=2, comment=3,
    // number=4, type/function=5.
    const int dark_colors[] = {0xd69c56, 0x7891ce, 0x55996a, 0xa8ceb5, 0xaadcdc};
    const int light_colors[] = {0xff0000, 0x1515a3, 0x008000, 0x588609, 0x265e79};
    const int* colors = dark ? dark_colors : light_colors;
    for (int i = 0; i < 5; ++i) {
      SendDirect(widget, SCI_STYLESETFORE, i + 1, colors[i]);
    }
    SendDirect(widget, SCI_SETCARETFORE, fg);
    SendDirect(widget, SCI_SETSELBACK, 1, dark ? 0x704026 : 0xe8d6ad);
    SendDirect(widget, SCI_CALLTIPSETBACK, dark ? 0x3b302c : 0xf7f7f7);
    SendDirect(widget, SCI_CALLTIPSETFORE, fg);
    for (int i = 8; i < 11; ++i) {
      SendDirect(widget, SCI_INDICSETSTYLE, i, INDIC_SQUIGGLE);
      SendDirect(widget, SCI_INDICSETFORE, i,
                 i == 8 ? 0x5555ff : i == 9 ? 0x00bbff : 0xffbb55);
    }
    const int zoom = static_cast<int>(SendDirect(widget, SCI_GETZOOM));
    const int extra = std::max(1, std::max(6, font_size_pt_ + zoom) / 5);
    SendDirect(widget, SCI_SETEXTRAASCENT, extra);
    SendDirect(widget, SCI_SETEXTRADESCENT, extra);
  });
}

// Compositor screenshots are not part of the editor transport on Linux.
// Return failure explicitly until a portal-backed capture is implemented.
bool ScintillaRegistry::CaptureWindowToFile(const std::string&) { return false; }
std::string ScintillaRegistry::CaptureWindowToBase64() { return {}; }
}  // namespace extension

LYNX_EXTERN_C lynx_native_view_t* scintilla_view_create_view(void* opaque) {
  return (new extension::ScintillaView(static_cast<lynx_view_t*>(opaque)))
      ->native_view();
}
