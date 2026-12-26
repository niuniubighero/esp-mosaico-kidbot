#!/usr/bin/env python3
"""Generate the kidbot 480x480 GSP scene and full 32-emotion Grok Ball C tables.

Reads verbatim 25x2x48 eye rings and all 32 EMOTION_SEED presets from
tools/grok_seed.json (exported from tycoding/grok-ball, MIT License).

Outputs:
  components/app_kid/ui/face_canvas.png   (480x480 opaque RGB canvas target)
  components/app_kid/ui/main.json
  components/app_kid/generated/kid_face_data.inc
"""
import json
import math
import pathlib
import struct
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
SEED_PATH = ROOT / "tools" / "grok_seed.json"
UI_DIR = ROOT / "components" / "app_kid" / "ui"
UI = UI_DIR / "main.json"
PNG = UI_DIR / "face_canvas.png"
INC = ROOT / "components" / "app_kid" / "generated" / "kid_face_data.inc"

CANVAS_W = 480
CANVAS_H = 480

INK = {"theme": "ink"}
SURFACE = {"theme": "surface"}
SUB = {"theme": "sub"}
CARD = {"theme": "card"}
ACCENT = {"theme": "accent"}
BTN_FG = {"theme": "btn_fg"}

THEMES = [  # name, surface, ink, sub, card, accent, btn_fg
    ("black",  "#000000", "#FFFFFF", "#9CA5B4", "#161922", "#E8EDF5", "#0E1117"),
    ("white",  "#FFFFFF", "#151922", "#5D6676", "#F0F2F6", "#232936", "#FFFFFF"),
    ("green",  "#C7E0AD", "#172A12", "#455E34", "#D9ECC5", "#3E6B2C", "#FFFFFF"),
    ("yellow", "#DFE0AD", "#282610", "#615D35", "#ECEDCA", "#7A6F1D", "#FFFFFF"),
    ("blue",   "#ADE0E0", "#0E282B", "#355F64", "#C7ECEC", "#206F77", "#FFFFFF"),
    ("purple", "#B475E0", "#1C0D2C", "#48296A", "#C996EC", "#4F1D7A", "#FFFFFF"),
]

ANIM_TARGET_MAP = {"body": 0, "eyes": 1, "left": 2, "right": 3}
ANIM_PROP_MAP = {"x": 0, "y": 1, "lookX": 2, "lookY": 3, "open": 4, "scale": 5, "rotate": 6}
ANIM_TYPE_MAP = {"sine": 0, "glance": 1, "blink": 2, "pulse": 3, "jitter": 4, "scan": 5}


def write_opaque_rgb_png(path: pathlib.Path, w: int, h: int) -> None:
    def chunk(tag: bytes, data: bytes) -> bytes:
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        )

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    raw_row = b"\x00" + (b"\x00\x00\x00" * w)
    idat = zlib.compress(raw_row * h, level=9)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")
    path.write_bytes(png)


objects = []


def add(obj):
    objects.append(obj)
    return len(objects) - 1


HEAD = {
    "screen": "kid", "w": 480, "h": 480, "screen_bg": "#000000",
    "themes": {n: {"type": "color", "default": d, "dynamic": True}
               for n, d in (("surface", "#000000"), ("ink", "#FFFFFF"),
                            ("sub", "#9CA5B4"), ("card", "#161922"),
                            ("accent", "#E8EDF5"), ("btn_fg", "#0E1117"))},
    "font": "fonts/NotoSansSC-Medium.ttf", "default_font_size": 22,
}

# --------------------------------------------------------------- home screen
add({"type": "container", "name": "home_root", "x": 0, "y": 0, "w": 480, "h": 480,
     "bg_color": SURFACE, "bind": "home_root_visible", "bind_target": "visible",
     "parent": -1})

# Full-screen 480x480 direct-draw Canvas so eyes scale generously without cropping.
add({"type": "image", "name": "face_canvas", "parent_name": "home_root",
     "x": 0, "y": 0, "w": CANVAS_W, "h": CANVAS_H,
     "image": "face_canvas.png", "codec": "raw",
     "bind": "face_canvas", "bind_target": "resource"})

# Tactile long-press feedback right beneath the physical top-right AI button.
add({"type": "container", "name": "ai_detent_3_wrap", "parent_name": "home_root",
     "x": 334, "y": 0, "w": 128, "h": 54, "bg_color": "#00000000",
     "hidden": True, "bind": "ai_detent_3_visible", "bind_target": "visible"})
add({"type": "shape", "name": "ai_detent_3", "parent_name": "ai_detent_3_wrap",
     "x": 12, "y": {"default": 4, "min": 0, "max": 28}, "w": 104, "h": 20,
     "shape": "rect", "radius": 10, "bg_color": INK, "opacity": 55})

add({"type": "container", "name": "ai_detent_2_wrap", "parent_name": "home_root",
     "x": 350, "y": 0, "w": 96, "h": 48, "bg_color": "#00000000",
     "hidden": True, "bind": "ai_detent_2_visible", "bind_target": "visible"})
add({"type": "shape", "name": "ai_detent_2", "parent_name": "ai_detent_2_wrap",
     "x": 10, "y": {"default": 2, "min": 0, "max": 26}, "w": 76, "h": 14,
     "shape": "rect", "radius": 7, "bg_color": INK, "opacity": 115})

add({"type": "container", "name": "ai_detent_1_wrap", "parent_name": "home_root",
     "x": 366, "y": 0, "w": 64, "h": 42, "bg_color": "#00000000",
     "hidden": True, "bind": "ai_detent_1_visible", "bind_target": "visible"})
add({"type": "shape", "name": "ai_detent_1", "parent_name": "ai_detent_1_wrap",
     "x": 8, "y": {"default": 0, "min": 0, "max": 26}, "w": 48, "h": 9,
     "shape": "rect", "radius": 5, "bg_color": INK, "opacity": 235})

# Dual static-color rolling subtitle labels (GSPC binds runtime text colors once):
# - caption_text_light: crisp white on dark theme 0 (Grok Black)
# - caption_text_dark: high-contrast dark ink on light/pastel themes 1..5
add({"type": "label", "name": "caption_text_light", "parent_name": "home_root", "x": 44,
     "y": 386, "w": 392, "h": 64, "text": "", "font_size": 24, "fg_color": "#F7F9FC",
     "text_align": "center", "bind": "caption_text_light", "hidden": True})
add({"type": "label", "name": "caption_text_dark", "parent_name": "home_root", "x": 44,
     "y": 386, "w": 392, "h": 64, "text": "", "font_size": 24, "fg_color": "#151922",
     "text_align": "center", "bind": "caption_text_dark", "hidden": True})

# Touch target over the screen.
add({"type": "button", "name": "face_touch", "parent_name": "home_root", "x": 30,
     "y": 60, "w": 420, "h": 325, "radius": 120, "bg_color": "#00000000",
     "fg_color": "#00000000", "font_size": 14,
     "events": [{"event": "press", "action": "call", "target_name": "face_press"},
                {"event": "release", "action": "call", "target_name": "face_release"}]})

# ------------------------------------------------------------ settings page
# iOS 26 dark frosted-glass aesthetic using pre-blended opaque fills for fast
# DMA-friendly OLED rendering (zero multi-layer software alpha-blending stalls)
# and only 4 consolidated TTF font sizes (14, 16, 19, 24).
add({"type": "container", "name": "settings_panel", "x": 0, "y": 0, "w": 480, "h": 480,
     "bg_color": "#090C14", "hidden": True, "bind": "settings_panel_visible",
     "bind_target": "visible", "parent": -1})

add({"type": "container", "name": "settings_sheet", "parent_name": "settings_panel",
     "x": 0, "y": {"default": -320, "min": -320, "max": 20}, "w": 480, "h": 480,
     "bg_color": "#0F1422", "radius": 42, "border_color": "#28334A",
     "border_width": 1, "clip_children": True})


def ss(obj):
    obj["parent_name"] = "settings_sheet"
    return add(obj)


def ph(obj):
    obj["parent_name"] = "set_page_home"
    return add(obj)


def pc(obj):
    obj["parent_name"] = "set_page_ctrl"
    return add(obj)


def pp(obj):
    obj["parent_name"] = "set_page_pair"
    return add(obj)


def pw(obj):
    obj["parent_name"] = "set_page_wifi"
    return add(obj)


def kb(obj):
    obj["parent_name"] = "kb_overlay"
    return add(obj)


def mk_label(add_fn, name, text, x, y, w, h, size, color="#F8FAFC", align="left",
             bind=None, charset=None, is_input=False):
    o = {"type": "label", "name": name, "x": x, "y": y, "w": w, "h": h, "text": text,
         "font_size": size, "fg_color": color, "text_align": align}
    if bind:
        o["bind"] = bind
    if is_input:
        o["bind_target"] = "text"
        o["input"] = True
    if charset:
        o["font_charset"] = charset
    return add_fn(o)


ASCII_PRINT = " !\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~"
URL_CHARSET = ASCII_PRINT
STATUS_CHARSET = (
    ASCII_PRINT + "·…，。"
    "已连接未配对正在失败成功云端局域网自定义断开"
    "输入位码请核检查网络中音量字幕开启关闭"
    "黑纯白绿黄蓝紫扫描手动刷新无发现密码开放信号切换或重新配置编辑地址"
)

# Top grabber + iOS 26 4-tab segmented glass pill (Overview | Control | Service | WiFi)
TAB_XS = [46, 144, 242, 340]
TAB_LABELS = ["概览", "控制", "服务", "WiFi"]
ss({"type": "shape", "name": "set_grabber", "shape": "rect", "x": 218, "y": 12,
    "w": 44, "h": 5, "radius": 3, "bg_color": "#4B5973"})
ss({"type": "container", "name": "set_tab_bar", "x": 42, "y": 26, "w": 396, "h": 40,
    "radius": 20, "bg_color": "#192133", "border_color": "#2F3D58", "border_width": 1})
ss({"type": "container", "name": "set_tab_thumb",
    "x": {"default": TAB_XS[0], "min": TAB_XS[0], "max": TAB_XS[3]}, "y": 30, "w": 94, "h": 32,
    "radius": 16, "bg_color": "#32405C", "border_color": "#52668D", "border_width": 1})
for i, tlabel in enumerate(TAB_LABELS):
    ss({"type": "button", "name": f"set_tab_{i}", "x": 42 + i * 99, "y": 26, "w": 99, "h": 40,
        "radius": 20, "bg_color": "#00000000", "fg_color": "#F8FAFC", "font_size": 16,
        "text": tlabel, "events": [{"event": "click", "action": "call",
                                    "target_name": "settings_tab", "arg": i}]})

# Horizontal swipe PageFlow (4 pages, cyclic=True)
ss({"type": "page_flow", "name": "settings_pages", "x": 0, "y": 74, "w": 480, "h": 336,
    "bg_color": "#00000000", "axis": "horizontal", "page_count": 4, "selected": 0,
    "cyclic": True, "bar_height": 0,
    "pages": ["set_page_home", "set_page_ctrl", "set_page_pair", "set_page_wifi"]})

# ------------------------------------------------------- Page 0: Overview Home
add({"type": "layer", "name": "set_page_home", "parent_name": "settings_pages",
     "x": 0, "y": 0, "w": 480, "h": 336, "bg_color": "#00000000"})

# Overview Card 0: Battery status banner (BQ27220 fuel gauge)
ph({"type": "container", "name": "ov_bat_card", "x": 42, "y": 4, "w": 396, "h": 56,
    "radius": 22, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
ph({"type": "container", "name": "ov_bat_dot_ok", "x": 62, "y": 27, "w": 10, "h": 10,
    "radius": 5, "bg_color": "#30D158", "hidden": True,
    "bind": "ov_bat_dot_ok_visible", "bind_target": "visible"})
ph({"type": "container", "name": "ov_bat_dot_warn", "x": 62, "y": 27, "w": 10, "h": 10,
    "radius": 5, "bg_color": "#FF9F0A",
    "bind": "ov_bat_dot_warn_visible", "bind_target": "visible"})
ph({"type": "container", "name": "ov_bat_dot_chg", "x": 62, "y": 27, "w": 10, "h": 10,
    "radius": 5, "bg_color": "#0A84FF", "hidden": True,
    "bind": "ov_bat_dot_chg_visible", "bind_target": "visible"})
mk_label(ph, "ov_bat_title", "电量", 80, 20, 44, 22, 16, "#94A3B8")
mk_label(ph, "ov_bat_pct", "--%", 126, 17, 68, 28, 19, "#F8FAFC", "left",
         "ov_bat_pct", "0123456789%--")
mk_label(ph, "ov_bat_meta", "读取中", 196, 21, 164, 20, 14, "#94A3B8", "right",
         "ov_bat_meta", "0123456789.V· 充电中已充满放电低读取暂不可用")
# Crisp iOS-style segmented battery glyph (4 cells: 0..25..50..75..100%)
ph({"type": "container", "name": "ov_bat_body", "x": 368, "y": 20, "w": 46, "h": 24,
    "radius": 7, "bg_color": "#0C101B", "border_color": "#64748B", "border_width": 2})
ph({"type": "container", "name": "ov_bat_nub", "x": 415, "y": 27, "w": 4, "h": 10,
    "radius": 2, "bg_color": "#64748B"})
for i in range(4):
    ph({"type": "container", "name": f"ov_bat_seg_{i}", "x": 374 + i * 9, "y": 26,
        "w": 7, "h": 12, "radius": 2, "bg_color": "#30D158", "hidden": True,
        "bind": f"ov_bat_seg_{i}_visible", "bind_target": "visible"})
ph({"type": "container", "name": "ov_bat_seg_low", "x": 374, "y": 26,
    "w": 7, "h": 12, "radius": 2, "bg_color": "#FF453A", "hidden": True,
    "bind": "ov_bat_seg_low_visible", "bind_target": "visible"})

# Overview Card 1: Wi-Fi status (tap -> Page 3)
ph({"type": "container", "name": "ov_wifi_card", "x": 42, "y": 68, "w": 396, "h": 84,
    "radius": 24, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
ph({"type": "container", "name": "ov_wifi_dot_ok", "x": 64, "y": 86, "w": 11, "h": 11,
    "radius": 6, "bg_color": "#30D158", "hidden": True,
    "bind": "ov_wifi_dot_ok_visible", "bind_target": "visible"})
ph({"type": "container", "name": "ov_wifi_dot_warn", "x": 64, "y": 86, "w": 11, "h": 11,
    "radius": 6, "bg_color": "#FF9F0A",
    "bind": "ov_wifi_dot_warn_visible", "bind_target": "visible"})
ph({"type": "container", "name": "ov_wifi_dot_busy", "x": 64, "y": 86, "w": 11, "h": 11,
    "radius": 6, "bg_color": "#0A84FF", "hidden": True,
    "bind": "ov_wifi_dot_busy_visible", "bind_target": "visible"})
mk_label(ph, "ov_wifi_title", "Wi-Fi", 84, 78, 120, 24, 19, "#F8FAFC")
mk_label(ph, "ov_wifi_hint", "配置 >", 334, 79, 82, 22, 16, "#94A3B8", "right")
mk_label(ph, "ov_wifi_status", "未连接", 64, 105, 350, 22, 16, "#E2E8F0", "left",
         "ov_wifi_status", "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._-·… 已连接未断开失败中网络")
mk_label(ph, "ov_wifi_ip", "点击扫描并连接网络", 64, 127, 350, 20, 14, "#94A3B8", "left",
         "ov_wifi_ip", URL_CHARSET + "点击扫描并连接网络未获取")
ph({"type": "button", "name": "ov_wifi_btn", "x": 42, "y": 68, "w": 396, "h": 84,
    "radius": 24, "bg_color": "#00000000", "fg_color": "#00000000", "font_size": 14,
    "events": [{"event": "click", "action": "call", "target_name": "settings_tab", "arg": 3}]})

# Overview Card 2: Harness service status (tap -> Page 2)
ph({"type": "container", "name": "ov_svc_card", "x": 42, "y": 160, "w": 396, "h": 84,
    "radius": 24, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
ph({"type": "container", "name": "ov_svc_dot_ok", "x": 64, "y": 178, "w": 11, "h": 11,
    "radius": 6, "bg_color": "#30D158", "hidden": True,
    "bind": "ov_svc_dot_ok_visible", "bind_target": "visible"})
ph({"type": "container", "name": "ov_svc_dot_warn", "x": 64, "y": 178, "w": 11, "h": 11,
    "radius": 6, "bg_color": "#FF9F0A",
    "bind": "ov_svc_dot_warn_visible", "bind_target": "visible"})
ph({"type": "container", "name": "ov_svc_dot_busy", "x": 64, "y": 178, "w": 11, "h": 11,
    "radius": 6, "bg_color": "#0A84FF", "hidden": True,
    "bind": "ov_svc_dot_busy_visible", "bind_target": "visible"})
mk_label(ph, "ov_svc_title", "Harness 服务", 84, 170, 200, 24, 19, "#F8FAFC")
mk_label(ph, "ov_svc_hint", "配对 >", 334, 171, 82, 22, 16, "#94A3B8", "right")
mk_label(ph, "ov_svc_status", "未配对", 64, 197, 350, 22, 16, "#E2E8F0", "left",
         "ov_svc_status", " ·…，。已连接未配对正在失败成功请检查码网络")
mk_label(ph, "ov_svc_host", "云端 · kidbot.example.com:8788", 64, 219, 350, 20, 14, "#94A3B8", "left",
         "ov_svc_host", URL_CHARSET + " ·云端局域网自定义")
ph({"type": "button", "name": "ov_svc_btn", "x": 42, "y": 160, "w": 396, "h": 84,
    "radius": 24, "bg_color": "#00000000", "fg_color": "#00000000", "font_size": 14,
    "events": [{"event": "click", "action": "call", "target_name": "settings_tab", "arg": 2}]})

# Overview Card 3: Dual Quick Tiles (tap -> Page 1)
ph({"type": "container", "name": "ov_ctrl_card", "x": 42, "y": 252, "w": 192, "h": 76,
    "radius": 22, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
mk_label(ph, "ov_ctrl_title", "声音与字幕", 62, 260, 152, 22, 16, "#F8FAFC")
mk_label(ph, "ov_vol_text", "音量 70%", 62, 284, 152, 18, 14, "#CBD5E1", "left",
         "ov_vol_text", "0123456789% 音量")
mk_label(ph, "ov_cap_text", "字幕 已开启", 62, 303, 152, 18, 14, "#94A3B8", "left",
         "ov_cap_text", "字幕 已开启关闭")
ph({"type": "button", "name": "ov_ctrl_btn", "x": 42, "y": 252, "w": 192, "h": 76,
    "radius": 22, "bg_color": "#00000000", "fg_color": "#00000000", "font_size": 14,
    "events": [{"event": "click", "action": "call", "target_name": "settings_tab", "arg": 1}]})

ph({"type": "container", "name": "ov_theme_card", "x": 246, "y": 252, "w": 192, "h": 76,
    "radius": 22, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
mk_label(ph, "ov_theme_title", "外观主题", 266, 260, 152, 22, 16, "#F8FAFC")
mk_label(ph, "ov_theme_text", "Grok 黑", 266, 284, 152, 18, 14, "#CBD5E1", "left",
         "ov_theme_text", "Grok 黑纯白色绿黄蓝紫 ")
mk_label(ph, "ov_theme_hint", "6 套配色 >", 266, 303, 152, 18, 14, "#94A3B8")
ph({"type": "button", "name": "ov_theme_btn", "x": 246, "y": 252, "w": 192, "h": 76,
    "radius": 22, "bg_color": "#00000000", "fg_color": "#00000000", "font_size": 14,
    "events": [{"event": "click", "action": "call", "target_name": "settings_tab", "arg": 1}]})

# ------------------------------------------------------- Page 1: Control Center
add({"type": "layer", "name": "set_page_ctrl", "parent_name": "settings_pages",
     "x": 480, "y": 0, "w": 480, "h": 336, "bg_color": "#00000000"})

pc({"type": "container", "name": "vol_card", "x": 42, "y": 6, "w": 396, "h": 98,
    "radius": 26, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
mk_label(pc, "set_vol_label", "音量", 64, 18, 160, 28, 19, "#F8FAFC")
mk_label(pc, "set_vol_value", "70%", 318, 18, 96, 28, 19, "#94A3B8", "right",
         "vol_value", "0123456789% ")
pc({"type": "slider", "name": "vol_slider", "x": 64, "y": 54, "w": 352, "h": 38,
    "min": 0, "max": 100, "value": 70, "track_size": 24, "radius": 12,
    "bg_color": "#2D384F", "fg_color": "#F8FAFC", "knob_color": "#FFFFFF",
    "events": [{"event": "value", "action": "call", "target_name": "vol_change"},
               {"event": "release", "action": "call", "target_name": "vol_release"}]})

CAP_KNOB_OFF_X = 334
CAP_KNOB_ON_X = 380
pc({"type": "container", "name": "cap_card", "x": 42, "y": 116, "w": 396, "h": 68,
    "radius": 26, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
mk_label(pc, "set_text_label", "对话字幕", 64, 135, 200, 30, 19, "#F8FAFC")
pc({"type": "container", "name": "cap_track_on", "x": 330, "y": 131, "w": 84,
    "h": 38, "radius": 19, "bg_color": "#30D158", "hidden": True,
    "bind": "cap_on_visible", "bind_target": "visible"})
pc({"type": "container", "name": "cap_track_off", "x": 330, "y": 131, "w": 84,
    "h": 38, "radius": 19, "bg_color": "#334155",
    "bind": "cap_off_visible", "bind_target": "visible"})
pc({"type": "container", "name": "cap_knob", "bg_color": "#FFFFFF",
    "w": 30, "h": 30, "radius": 15,
    "x": {"default": CAP_KNOB_OFF_X, "min": 332, "max": 384}, "y": 135})
pc({"type": "button", "name": "cap_toggle", "x": 316, "y": 120, "w": 110, "h": 60,
    "radius": 26, "bg_color": "#00000000", "fg_color": "#00000000", "font_size": 14,
    "events": [{"event": "click", "action": "call", "target_name": "cap_toggle"}]})

pc({"type": "container", "name": "theme_card", "x": 42, "y": 196, "w": 396, "h": 114,
    "radius": 26, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
mk_label(pc, "set_theme_label", "外观主题", 64, 208, 200, 28, 19, "#F8FAFC")
DOT, GAP, DOT_Y = 44, 16, 248
DOT_X0 = (480 - (6 * DOT + 5 * GAP)) // 2
for i, (_tname, surface, *_rest) in enumerate(THEMES):
    dot_bg = "#1C1C1E" if i == 0 else ("#FFFFFF" if i == 1 else surface)
    border = "#94A3B8" if i in (0, 1) else "#000000"
    pc({"type": "button", "name": f"theme_dot_{i}", "x": DOT_X0 + i * (DOT + GAP),
        "y": DOT_Y, "w": DOT, "h": DOT, "radius": DOT // 2, "bg_color": dot_bg,
        "fg_color": dot_bg, "font_size": 14, "border_color": border, "border_width": 2,
        "events": [{"event": "click", "action": "call", "target_name": "theme_pick",
                    "arg": i}]})
pc({"type": "container", "name": "theme_ring", "w": DOT + 12,
    "h": DOT + 12, "radius": (DOT + 12) // 2, "bg_color": "#00000000",
    "border_color": "#FFFFFF", "border_width": 3,
    "x": {"default": DOT_X0 - 6, "min": DOT_X0 - 6, "max": DOT_X0 + 5 * (DOT + GAP) - 6},
    "y": DOT_Y - 6})

# ---------------------------------------------- Page 2: Harness Pairing + URL
add({"type": "layer", "name": "set_page_pair", "parent_name": "settings_pages",
     "x": 960, "y": 0, "w": 480, "h": 336, "bg_color": "#00000000"})

pp({"type": "container", "name": "pair_srv_card", "x": 42, "y": 4, "w": 396, "h": 82,
    "radius": 24, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
pp({"type": "container", "name": "pair_dot_ok", "x": 62, "y": 21,
    "w": 10, "h": 10, "radius": 5, "bg_color": "#30D158", "hidden": True,
    "bind": "pair_dot_ok_visible", "bind_target": "visible"})
pp({"type": "container", "name": "pair_dot_warn", "x": 62, "y": 21,
    "w": 10, "h": 10, "radius": 5, "bg_color": "#FF9F0A",
    "bind": "pair_dot_warn_visible", "bind_target": "visible"})
pp({"type": "container", "name": "pair_dot_busy", "x": 62, "y": 21,
    "w": 10, "h": 10, "radius": 5, "bg_color": "#0A84FF", "hidden": True,
    "bind": "pair_dot_busy_visible", "bind_target": "visible"})
mk_label(pp, "pair_status_label", "未配对", 80, 14, 168, 24, 16, "#F8FAFC", "left",
         "pair_status", STATUS_CHARSET)
pp({"type": "container", "name": "pair_srv_bg", "x": 254, "y": 12, "w": 80, "h": 32,
    "radius": 16, "bg_color": "#263147", "border_color": "#3E4E6E", "border_width": 1})
mk_label(pp, "pair_srv_label", "云端", 254, 19, 80, 20, 14, "#F8FAFC", "center",
         "pair_srv_label", STATUS_CHARSET)
pp({"type": "button", "name": "pair_srv_btn", "x": 254, "y": 12, "w": 80, "h": 32,
    "radius": 16, "bg_color": "#00000000", "fg_color": "#00000000", "font_size": 14,
    "events": [{"event": "click", "action": "call", "target_name": "pair_srv_toggle"}]})
pp({"type": "button", "name": "pair_edit_btn", "x": 340, "y": 12, "w": 84, "h": 32,
    "radius": 16, "bg_color": "#183354", "border_color": "#3B82F6", "border_width": 1,
    "fg_color": "#BAE6FD", "font_size": 14, "text": "改地址",
    "events": [{"event": "click", "action": "call", "target_name": "pair_edit_url"}]})
mk_label(pp, "pair_url_label", "kidbot.example.com:8788", 62, 52, 360, 24, 14, "#94A3B8",
         "left", "pair_url", URL_CHARSET)
pp({"type": "button", "name": "pair_url_btn", "x": 56, "y": 48, "w": 368, "h": 32,
    "radius": 10, "bg_color": "#00000000", "fg_color": "#00000000", "font_size": 14,
    "events": [{"event": "click", "action": "call", "target_name": "pair_edit_url"}]})

pp({"type": "container", "name": "pair_pad_card", "x": 42, "y": 92, "w": 396, "h": 236,
    "radius": 26, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
pp({"type": "container", "name": "pair_code_bg", "x": 58, "y": 101, "w": 364, "h": 38,
    "radius": 15, "bg_color": "#0C101B", "border_color": "#2C3850", "border_width": 1})
mk_label(pp, "pair_code_label", "输入 6 位配对码", 58, 107, 364, 26, 19, "#F8FAFC",
         "center", "pair_code", STATUS_CHARSET)

KEY_ROWS = [
    [("1", 1, "num"), ("2", 2, "num"), ("3", 3, "num")],
    [("4", 4, "num"), ("5", 5, "num"), ("6", 6, "num")],
    [("7", 7, "num"), ("8", 8, "num"), ("9", 9, "num")],
    [("退格", 10, "del"), ("0", 0, "num"), ("配对", 11, "ok")],
]
KX0, KY0, KW, KH, KGX, KGY = 58, 146, 114, 38, 11, 6
for r, row in enumerate(KEY_ROWS):
    for c, (ktext, karg, kkind) in enumerate(row):
        if kkind == "ok":
            bg, bd = "#0A84FF", "#60A5FA"
        elif kkind == "del":
            bg, bd = "#1F283B", "#32405C"
        else:
            bg, bd = "#273248", "#3B4A68"
        pp({"type": "button", "name": f"pair_key_{karg}",
            "x": KX0 + c * (KW + KGX), "y": KY0 + r * (KH + KGY), "w": KW, "h": KH,
            "radius": 14, "bg_color": bg, "border_color": bd, "border_width": 1,
            "fg_color": "#F8FAFC", "font_size": 19 if kkind == "num" else 16,
            "text": ktext,
            "events": [{"event": "click", "action": "call",
                        "target_name": "pair_key", "arg": karg}]})

# ------------------------------------------------------- Page 3: Wi-Fi Setup
add({"type": "layer", "name": "set_page_wifi", "parent_name": "settings_pages",
     "x": 1440, "y": 0, "w": 480, "h": 336, "bg_color": "#00000000"})

pw({"type": "container", "name": "wifi_hdr_card", "x": 42, "y": 4, "w": 396, "h": 78,
    "radius": 24, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
pw({"type": "container", "name": "wifi_dot_ok", "x": 62, "y": 21, "w": 10, "h": 10,
    "radius": 5, "bg_color": "#30D158", "hidden": True,
    "bind": "wifi_dot_ok_visible", "bind_target": "visible"})
pw({"type": "container", "name": "wifi_dot_warn", "x": 62, "y": 21, "w": 10, "h": 10,
    "radius": 5, "bg_color": "#FF9F0A",
    "bind": "wifi_dot_warn_visible", "bind_target": "visible"})
pw({"type": "container", "name": "wifi_dot_busy", "x": 62, "y": 21, "w": 10, "h": 10,
    "radius": 5, "bg_color": "#0A84FF", "hidden": True,
    "bind": "wifi_dot_busy_visible", "bind_target": "visible"})
mk_label(pw, "wifi_status_label", "未连接", 80, 14, 168, 24, 16, "#F8FAFC", "left",
         "wifi_status", STATUS_CHARSET)
mk_label(pw, "wifi_cur_label", "点击扫描附近网络", 62, 46, 192, 22, 14, "#94A3B8", "left",
         "wifi_cur", STATUS_CHARSET)
pw({"type": "button", "name": "wifi_scan_btn", "x": 260, "y": 20, "w": 76, "h": 38,
    "radius": 16, "bg_color": "#263147", "border_color": "#3E4E6E", "border_width": 1,
    "fg_color": "#F8FAFC", "font_size": 16, "text": "扫描",
    "events": [{"event": "click", "action": "call", "target_name": "wifi_scan"}]})
pw({"type": "button", "name": "wifi_manual_btn", "x": 342, "y": 20, "w": 80, "h": 38,
    "radius": 16, "bg_color": "#263147", "border_color": "#3E4E6E", "border_width": 1,
    "fg_color": "#F8FAFC", "font_size": 16, "text": "手动",
    "events": [{"event": "click", "action": "call", "target_name": "wifi_manual"}]})

pw({"type": "container", "name": "wifi_list_card", "x": 42, "y": 88, "w": 396, "h": 240,
    "radius": 26, "bg_color": "#1B2335", "border_color": "#313E59", "border_width": 1})
for i in range(4):
    ry = 100 + i * 54
    pw({"type": "container", "name": f"wifi_row_{i}", "x": 56, "y": ry, "w": 368, "h": 46,
        "radius": 16, "bg_color": "#222C40", "border_color": "#34425E", "border_width": 1})
    mk_label(pw, f"wifi_ap_ssid_{i}", "" if i > 0 else "点击右上角扫描 Wi-Fi",
             72, ry + 11, 250, 24, 16, "#F8FAFC", "left",
             f"wifi_ap_ssid_{i}", STATUS_CHARSET)
    mk_label(pw, f"wifi_ap_meta_{i}", "", 326, ry + 12, 82, 22, 14, "#94A3B8", "right",
             f"wifi_ap_meta_{i}", STATUS_CHARSET)
    pw({"type": "button", "name": f"wifi_row_btn_{i}", "x": 56, "y": ry, "w": 368, "h": 46,
        "radius": 16, "bg_color": "#00000000", "fg_color": "#00000000", "font_size": 14,
        "events": [{"event": "click", "action": "call", "target_name": "wifi_pick", "arg": i}]})

# Bottom 4 page indicator pills + Done glass button (inside R60 bottom safe area)
DOT_CXS = [216, 232, 248, 264]
for i, cx in enumerate(DOT_CXS):
    ss({"type": "container", "name": f"set_dot_{i}_on", "x": cx - 7, "y": 414,
        "w": 14, "h": 6, "radius": 3, "bg_color": "#FFFFFF", "hidden": (i != 0),
        "bind": f"set_dot_{i}_on_visible", "bind_target": "visible"})
    ss({"type": "container", "name": f"set_dot_{i}_off", "x": cx - 3, "y": 414,
        "w": 6, "h": 6, "radius": 3, "bg_color": "#475569", "hidden": (i == 0),
        "bind": f"set_dot_{i}_off_visible", "bind_target": "visible"})

ss({"type": "container", "name": "done_bg", "x": 164, "y": 426, "w": 152, "h": 40,
    "radius": 20, "bg_color": "#263147", "border_color": "#3E4E6E", "border_width": 1})
mk_label(ss, "done_label", "完成", 164, 434, 152, 24, 19, "#F8FAFC", "center")
ss({"type": "button", "name": "done_btn", "x": 164, "y": 426, "w": 152, "h": 40,
    "radius": 20, "bg_color": "#00000000", "fg_color": "#00000000", "font_size": 14,
    "events": [{"event": "click", "action": "call", "target_name": "settings_close"}]})

# Shared Keyboard Modal (direct child of static settings_panel so keyboard is never nested
# inside a dynamic-y container)
add({"type": "container", "name": "kb_overlay", "parent_name": "settings_panel",
     "x": 0, "y": 0, "w": 480, "h": 480, "bg_color": "#0B0F19",
     "hidden": True, "bind": "kb_overlay_visible", "bind_target": "visible"})
mk_label(kb, "kb_title", "编辑地址", 52, 28, 280, 30, 19, "#F8FAFC", "left",
         "kb_title", "Wi-Fi 编辑云端局域网地址输入名称密码 ")
kb({"type": "button", "name": "kb_cancel_btn", "x": 344, "y": 25, "w": 84, "h": 36,
    "radius": 18, "bg_color": "#263147", "border_color": "#3E4E6E", "border_width": 1,
    "fg_color": "#F8FAFC", "font_size": 16, "text": "取消",
    "events": [{"event": "click", "action": "call", "target_name": "kb_cancel"}]})
mk_label(kb, "kb_hint", "输入地址后按 OK 保存", 42, 68, 396, 22, 14, "#94A3B8", "left",
         "kb_hint", URL_CHARSET + "·输入地址网络名称密码开放可留空连接后按保存下一步或直接")
kb({"type": "container", "name": "kb_input_bg", "x": 36, "y": 96, "w": 408, "h": 48,
    "radius": 16, "bg_color": "#1B2233", "border_color": "#3B82F6", "border_width": 2})
mk_label(kb, "kb_input", "", 48, 106, 384, 28, 16, "#F8FAFC", "left",
         "kb_input", ASCII_PRINT, is_input=True)
kb({"type": "keyboard", "name": "kb_widget", "x": 24, "y": 156, "w": 432, "h": 252,
    "font_size": 16, "bg_color": "#111726", "fg_color": "#F8FAFC",
    "key_color": "#252F45", "function_color": "#1A2234", "ok_color": "#0A84FF",
    "key_radius": 10})

SCENE = dict(HEAD, objects=objects)

# ---------------------------------------------- generate C data (rings + 32)
def _signed_area(pts):
    n = len(pts)
    return 0.5 * sum(pts[i][0] * pts[(i + 1) % n][1] - pts[(i + 1) % n][0] * pts[i][1] for i in range(n))


def _build_smile_eye(cx: float, cy: float, rx: float = 23.0, ry: float = 22.0, thick: float = 13.0):
    """Build a single 48-point clockwise smiling crescent eye matching Grok Ball vertex ordering."""
    ht = thick * 0.5
    n_edge = 41
    n_cap = 16

    def spine_frame(u: float):
        sx = u * rx
        sy = ry * (u * u - 0.42)
        tx = rx
        ty = 2.0 * u * ry
        length = math.hypot(tx, ty)
        tx /= length
        ty /= length
        # Upward (outward) normal in screen coords (+y down)
        nx = ty
        ny = -tx
        return sx, sy, tx, ty, nx, ny

    dense = []
    # 1. Outer (upper) edge: u from -1 to +1
    for k in range(n_edge):
        u = -1.0 + 2.0 * k / (n_edge - 1)
        sx, sy, _tx, _ty, nx, ny = spine_frame(u)
        dense.append((cx + sx + nx * ht, cy + sy + ny * ht))

    # 2. Right semicircular end-cap: clockwise from +N through +T to -N
    sx, sy, tx, ty, nx, ny = spine_frame(1.0)
    for c in range(1, n_cap):
        a = math.pi * c / n_cap
        ca, sa = math.cos(a), math.sin(a)
        dense.append((cx + sx + (nx * ca + tx * sa) * ht, cy + sy + (ny * ca + ty * sa) * ht))

    # 3. Inner (lower) edge: u from +1 down to -1
    for k in range(n_edge - 1, -1, -1):
        u = -1.0 + 2.0 * k / (n_edge - 1)
        sx, sy, _tx, _ty, nx, ny = spine_frame(u)
        dense.append((cx + sx - nx * ht, cy + sy - ny * ht))

    # 4. Left semicircular end-cap: clockwise from -N through -T to +N
    sx, sy, tx, ty, nx, ny = spine_frame(-1.0)
    for c in range(1, n_cap):
        a = math.pi * c / n_cap
        ca, sa = math.cos(a), math.sin(a)
        dense.append((cx + sx + (-nx * ca - tx * sa) * ht, cy + sy + (-ny * ca - ty * sa) * ht))

    # Rotate so index 0 is exact top-center outer apex (min y with x ~= cx, angle ~= -90 deg)
    best_idx = min(range(len(dense)), key=lambda i: (dense[i][1], abs(dense[i][0] - cx)))
    dense = dense[best_idx:] + dense[:best_idx]

    # Ensure clockwise winding (area > 0 in screen coordinates)
    if _signed_area(dense) < 0:
        dense = [dense[0]] + list(reversed(dense[1:]))

    # Uniform arc-length resampling to exactly 48 vertices starting at index 0
    cum = [0.0]
    m = len(dense)
    for i in range(m):
        x0, y0 = dense[i]
        x1, y1 = dense[(i + 1) % m]
        cum.append(cum[-1] + math.hypot(x1 - x0, y1 - y0))
    total = cum[-1]
    out = []
    seg = 0
    for k in range(48):
        target = total * k / 48.0
        while seg + 1 < m and cum[seg + 1] < target:
            seg += 1
        d0, d1 = cum[seg], cum[seg + 1]
        t = (target - d0) / (d1 - d0) if d1 > d0 else 0.0
        x0, y0 = dense[seg]
        x1, y1 = dense[(seg + 1) % m]
        out.append([x0 + (x1 - x0) * t, y0 + (y1 - y0) * t])

    area = _signed_area(out)
    ang0 = math.degrees(math.atan2(out[0][1] - cy, out[0][0] - cx))
    assert len(out) == 48, f"expected 48 pts, got {len(out)}"
    assert area > 0, f"expected clockwise positive area, got {area}"
    assert abs(ang0 + 90.0) < 3.0, f"expected p0 near -90 deg, got {ang0:.2f}"
    return out


def build_happy_smile_ring():
    """Construct native ring 25 (left + right smiling eyes) in 0..228.54 head space."""
    return [
        _build_smile_eye(79.0, 114.27),
        _build_smile_eye(149.54, 114.27),
    ]


seed = json.loads(SEED_PATH.read_text(encoding="utf-8"))
expr = list(seed["expressions"]) + [build_happy_smile_ring()]
emotions = seed["emotions"]
id_to_idx = {e["id"]: i for i, e in enumerate(emotions)}

lines = [
    "/* Generated by tools/build_scene.py from tycoding/grok-ball (MIT). Do not edit. */",
    f"#define KID_CANVAS_W {CANVAS_W}",
    f"#define KID_CANVAS_H {CANVAS_H}",
    f"#define KID_RING_COUNT {len(expr)}",
    "#define KID_RING_PTS 48",
    "#define KID_RING_SCALE 16.0f",
    f"#define KID_PRESET_COUNT {len(emotions)}",
    "#define KID_MAX_POOL 6",
    "#define KID_MAX_ANIMS 3",
    "#define KID_MAX_SEQ 6",
    "",
    f"/* Quantized {len(expr)} x 2 x 48 (x, y) vertices in 1/16 px of Grok Ball 228.54 head space. */",
    "static const int16_t k_grok_rings[KID_RING_COUNT][2][KID_RING_PTS][2] = {",
]
for r_idx, ring in enumerate(expr):
    lines.append(f"    {{ /* ring {r_idx} */")
    for e_idx, eye in enumerate(ring):
        pairs = [f"{{{int(round(p[0] * 16))},{int(round(p[1] * 16))}}}" for p in eye]
        lines.append("        { " + ",".join(pairs) + " }" + ("," if e_idx == 0 else ""))
    lines.append("    }" + ("," if r_idx + 1 < len(expr) else ""))
lines.append("};\n")

# Emit exact 32 EMOTION_SEED presets
lines.append("static const grok_preset_t k_presets[KID_PRESET_COUNT] = {")
for idx, em in enumerate(emotions):
    pool = [25] if em["id"] == "10" else (em.get("pool") or [0])
    pool_pad = (pool + [0] * 6)[:6]
    pool_ms = em.get("poolMs") or [4000, 8000]
    blink_ms = em.get("blinkMs") or [0, 0]
    body = em.get("body") or {}
    eyes = em.get("eyes") or {}
    both = eyes.get("both") or {}
    le = {**both, **(eyes.get("left") or {})}
    re_ = {**both, **(eyes.get("right") or {})}
    openness = float(em.get("openness", 1.0))
    # Keep sleeping eyes clearly visible on 480x480 OLED (0.22 vs 0.08)
    if em["id"] == "00":
        openness = 0.22
    gaze = 0 if em.get("gaze") is False else 1
    zzz = 1 if body.get("zzz") else 0

    anims = em.get("anims") or []
    anim_inits = []
    for a in anims[:3]:
        tgt = ANIM_TARGET_MAP[a["target"]]
        prp = ANIM_PROP_MAP[a["prop"]]
        typ = ANIM_TYPE_MAP[a["type"]]
        amp = float(a.get("amp", 0.0))
        period = float(a.get("period", a.get("interval", 1000.0))) / 1000.0
        phase = float(a.get("phase", 0.0))
        speed = float(a.get("speed", 1.0))
        decay = float(a.get("decay", 0.0)) / 1000.0
        dur = float(a.get("dur", 0.0)) / 1000.0
        phase_s = float(a.get("phaseMs", 0.0)) / 1000.0
        anim_inits.append(
            f"{{{tgt},{prp},{typ},{amp:.3f}f,{period:.3f}f,{phase:.3f}f,"
            f"{speed:.2f}f,{decay:.3f}f,{dur:.3f}f,{phase_s:.3f}f}}"
        )
    while len(anim_inits) < 3:
        anim_inits.append("{0,0,0,0.0f,0.0f,0.0f,0.0f,0.0f,0.0f,0.0f}")

    seq = em.get("sequence") or {}
    seq_frames = seq.get("frames") or []
    settle = seq.get("settle", "base")
    if isinstance(settle, dict) and "next" in settle:
        settle_mode = 2
        settle_next = id_to_idx.get(settle["next"], 2)
    elif settle == "hold":
        settle_mode = 1
        settle_next = idx
    else:
        settle_mode = 0
        settle_next = idx

    seq_inits = []
    for fr in seq_frames[:6]:
        fb = fr.get("body") or {}
        fe = fr.get("eyes") or {}
        fboth = fe.get("both") or {}
        fl = {**fboth, **(fe.get("left") or {})}
        fr_ = {**fboth, **(fe.get("right") or {})}
        flags = 0
        bx = float(fb.get("x", 0.0))
        by_f = float(fb.get("y", 0.0))
        bsc = float(fb.get("scale", 1.0))
        brot = float(fb.get("rotate", 0.0))
        if "x" in fb:
            flags |= 1 << 0
        if "y" in fb:
            flags |= 1 << 1
        if "scale" in fb:
            flags |= 1 << 2
        if "rotate" in fb:
            flags |= 1 << 3
        l_open = float(fl.get("open", 1.0))
        r_open = float(fr_.get("open", 1.0))
        l_sc = float(fl.get("scaleX", fl.get("scale", 1.0)))
        r_sc = float(fr_.get("scaleX", fr_.get("scale", 1.0)))
        l_y = float(fl.get("y", 0.0))
        r_y = float(fr_.get("y", 0.0))
        if "open" in fl:
            flags |= 1 << 4
        if "open" in fr_:
            flags |= 1 << 5
        if "scaleX" in fl or "scale" in fl:
            flags |= 1 << 6
        if "scaleX" in fr_ or "scale" in fr_:
            flags |= 1 << 7
        if "y" in fl:
            flags |= 1 << 8
        if "y" in fr_:
            flags |= 1 << 9
        at_s = float(fr.get("at", 0.0)) / 1000.0
        seq_inits.append(
            f"{{{at_s:.3f}f,{flags}u,{bx:.2f}f,{by_f:.2f}f,{bsc:.2f}f,{brot:.2f}f,"
            f"{l_open:.2f}f,{r_open:.2f}f,{l_sc:.2f}f,{r_sc:.2f}f,{l_y:.2f}f,{r_y:.2f}f}}"
        )
    while len(seq_inits) < 6:
        seq_inits.append("{0.0f,0u,0.0f,0.0f,0.0f,0.0f,0.0f,0.0f,0.0f,0.0f,0.0f,0.0f}")

    lines.append(
        f"    {{ /* {idx:2d}: id={em['id']} {em['name']} */\n"
        f"      {{{','.join(str(x) for x in pool_pad)}}}, {len(pool)}, "
        f"{int(pool_ms[0])}, {int(pool_ms[1])}, {float(em.get('poolSpeed', 6.0)):.1f}f, "
        f"{int(blink_ms[0])}, {int(blink_ms[1])}, {openness:.2f}f, {gaze}, {zzz},\n"
        f"      {float(body.get('x', 0)):.2f}f, {float(body.get('y', 0)):.2f}f, "
        f"{float(body.get('rotate', 0)):.2f}f, {float(body.get('scale', 1)):.2f}f, "
        f"{float(body.get('breathe', 0.01)):.3f}f,\n"
        f"      {float(le.get('x', 0)):.2f}f, {float(le.get('y', 0)):.2f}f, "
        f"{float(le.get('scaleX', 1)):.2f}f, {float(le.get('scaleY', 1)):.2f}f, "
        f"{float(le.get('rotate', 0)):.2f}f, {float(le.get('lookX', 0)):.2f}f, {float(le.get('lookY', 0)):.2f}f,\n"
        f"      {float(re_.get('x', 0)):.2f}f, {float(re_.get('y', 0)):.2f}f, "
        f"{float(re_.get('scaleX', 1)):.2f}f, {float(re_.get('scaleY', 1)):.2f}f, "
        f"{float(re_.get('rotate', 0)):.2f}f, {float(re_.get('lookX', 0)):.2f}f, {float(re_.get('lookY', 0)):.2f}f,\n"
        f"      {len(anims)}, {{{', '.join(anim_inits)}}},\n"
        f"      {len(seq_frames)}, {settle_mode}, {settle_next}, {{{', '.join(seq_inits)}}}\n"
        f"    }}" + ("," if idx + 1 < len(emotions) else "")
    )
lines.append("};\n")

dot_lines = ", ".join(
    f"{{0x{int(s[1:], 16):06X}u, 0x{int(i[1:], 16):06X}u, 0x{int(b[1:], 16):06X}u, "
    f"0x{int(c[1:], 16):06X}u, 0x{int(ac[1:], 16):06X}u, 0x{int(bf[1:], 16):06X}u}}"
    for _n, s, i, b, c, ac, bf in THEMES
)
lines.append("static const theme_rgb_t k_themes[6] = { " + dot_lines + " };")
lines.append(f"#define KID_THEME_DOT_X0 {DOT_X0}")
lines.append(f"#define KID_THEME_DOT_STRIDE {DOT + GAP}")
lines.append(f"#define KID_THEME_RING_PAD 6")
lines.append(f"#define KID_TAB_X0 {TAB_XS[0]}")
lines.append(f"#define KID_TAB_X1 {TAB_XS[1]}")
lines.append(f"#define KID_TAB_X2 {TAB_XS[2]}")
lines.append(f"#define KID_TAB_X3 {TAB_XS[3]}")
lines.append(f"#define KID_CAP_KNOB_OFF_X {CAP_KNOB_OFF_X}")
lines.append(f"#define KID_CAP_KNOB_ON_X {CAP_KNOB_ON_X}")
lines.append("")

UI_DIR.mkdir(parents=True, exist_ok=True)
INC.parent.mkdir(parents=True, exist_ok=True)
write_opaque_rgb_png(PNG, CANVAS_W, CANVAS_H)
UI.write_text(json.dumps(SCENE, ensure_ascii=False, indent=1), encoding="utf-8")
INC.write_text("\n".join(lines), encoding="utf-8")
print(f"wrote canvas={CANVAS_W}x{CANVAS_H} rings={len(expr)}x2x48 presets={len(emotions)} objects={len(objects)}")
