#!/usr/bin/env python3
"""Generates OpenForge's Halo CE-styled menu assets and XML definitions:
- Renders button textures (unselected/selected) and screen headers using OpenCE-Regular.ttf
- Writes port/assets/menus/ce/main_menu.openforge.port.xml
- Updates port/assets/menus/menus.json deterministically
"""

import json
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parent.parent
FONT_PATH = ROOT / "port/assets/fonts/OpenCE-Regular.ttf"
MENUS_DIR = ROOT / "port/assets/menus"
MENUS_JSON = MENUS_DIR / "menus.json"
OUT_DIR = MENUS_DIR / "ce/port/openforge"
XML_REL = "ce/main_menu.openforge.port.xml"
XML_PATH = MENUS_DIR / XML_REL
VERSION_H = ROOT / "port/openforge/include/openforge_version.h"


def read_version() -> str:
    if VERSION_H.is_file():
        for line in VERSION_H.read_text(encoding="utf-8").splitlines():
            if "#define OPENFORGE_VERSION_STRING" in line:
                return line.split('"')[1]
    return "0.1.0"


def render_menu_button(text: str, out_base: str, width_units: int = 320) -> list:
    """Render unselected (__0) and selected (__1) Halo CE-style menu item PNGs."""
    w, h = width_units * 4, 256
    font = ImageFont.truetype(str(FONT_PATH), 88)
    paths = []
    for selected in (0, 1):
        img = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        if selected:
            plate = Image.new("RGBA", (w, h), (0, 0, 0, 0))
            pd = ImageDraw.Draw(plate)
            pd.rounded_rectangle([18, 56, w - 18, h - 56], radius=16, fill=(22, 108, 196, 105),
                                 outline=(110, 200, 255, 190), width=4)
            plate = plate.filter(ImageFilter.GaussianBlur(radius=3))
            img = Image.alpha_composite(img, plate)

        txt_layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        td = ImageDraw.Draw(txt_layer)
        bbox = td.textbbox((0, 0), text, font=font)
        tw = bbox[2] - bbox[0]
        th = bbox[3] - bbox[1]
        tx = (w - tw) // 2 - bbox[0]
        ty = (h - th) // 2 - bbox[1]
        color = (232, 248, 255, 255) if selected else (130, 196, 250, 240)
        glow_color = (70, 185, 255, 210) if selected else (28, 110, 200, 120)

        glow = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        gd = ImageDraw.Draw(glow)
        gd.text((tx, ty), text, font=font, fill=glow_color)
        glow = glow.filter(ImageFilter.GaussianBlur(radius=10 if selected else 5))
        img = Image.alpha_composite(img, glow)

        td.text((tx, ty), text, font=font, fill=color)
        img = Image.alpha_composite(img, txt_layer)

        fname = f"{out_base}__{selected}.png"
        out_path = OUT_DIR / fname
        img.save(out_path, "PNG")
        paths.append(f"ce/port/openforge/{fname}")
    return paths


def render_header(text: str, out_name: str) -> str:
    """Render screen header PNG in Halo CE's 2048x256 high-res header format."""
    w, h = 2048, 256
    font = ImageFont.truetype(str(FONT_PATH), 104)
    img = Image.new("RGBA", (w, h), (0, 0, 0, 0))

    glow = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)
    gd.text((40, 62), text, font=font, fill=(60, 170, 255, 190))
    glow = glow.filter(ImageFilter.GaussianBlur(radius=8))
    img = Image.alpha_composite(img, glow)

    td = ImageDraw.Draw(img)
    td.text((40, 62), text, font=font, fill=(228, 244, 255, 255))

    out_path = OUT_DIR / out_name
    img.save(out_path, "PNG")
    return f"ce/port/openforge/{out_name}"


def build_xml(version: str) -> str:
    coop_screen = "main_menu/openforge/coop_forge_screen"
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<!-- OpenForge dedicated main menu and workflow screens (tools/openforge_menus.py) -->
<menus>
\t<!-- Custom OpenForge bitmaps -->
\t<bitmap name="openforge/menu_edit_map">
\t\t<frame png="ce/port/openforge/menu_edit_map__0.png" width="320" height="64"/>
\t\t<frame png="ce/port/openforge/menu_edit_map__1.png" width="320" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/menu_coop_forge">
\t\t<frame png="ce/port/openforge/menu_coop_forge__0.png" width="320" height="64"/>
\t\t<frame png="ce/port/openforge/menu_coop_forge__1.png" width="320" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/menu_test_map">
\t\t<frame png="ce/port/openforge/menu_test_map__0.png" width="320" height="64"/>
\t\t<frame png="ce/port/openforge/menu_test_map__1.png" width="320" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/menu_asset_packs">
\t\t<frame png="ce/port/openforge/menu_asset_packs__0.png" width="320" height="64"/>
\t\t<frame png="ce/port/openforge/menu_asset_packs__1.png" width="320" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/menu_uimap_builder">
\t\t<frame png="ce/port/openforge/menu_uimap_builder__0.png" width="320" height="64"/>
\t\t<frame png="ce/port/openforge/menu_uimap_builder__1.png" width="320" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/menu_test_solo">
\t\t<frame png="ce/port/openforge/menu_test_solo__0.png" width="320" height="64"/>
\t\t<frame png="ce/port/openforge/menu_test_solo__1.png" width="320" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/menu_test_coop">
\t\t<frame png="ce/port/openforge/menu_test_coop__0.png" width="320" height="64"/>
\t\t<frame png="ce/port/openforge/menu_test_coop__1.png" width="320" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/menu_test_mp">
\t\t<frame png="ce/port/openforge/menu_test_mp__0.png" width="320" height="64"/>
\t\t<frame png="ce/port/openforge/menu_test_mp__1.png" width="320" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/header_edit_map">
\t\t<frame png="ce/port/openforge/header_edit_map.png" width="512" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/header_coop_forge">
\t\t<frame png="ce/port/openforge/header_coop_forge.png" width="512" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/header_test_map">
\t\t<frame png="ce/port/openforge/header_test_map.png" width="512" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/header_asset_packs">
\t\t<frame png="ce/port/openforge/header_asset_packs.png" width="512" height="64"/>
\t</bitmap>
\t<bitmap name="openforge/header_uimap_builder">
\t\t<frame png="ce/port/openforge/header_uimap_builder.png" width="512" height="64"/>
\t</bitmap>

\t<!-- Main Menu Root -->
\t<widget name="main_menu/openforge_subtitle" type="text" controller="1" left="170" top="182" width="300" height="22" text="OPENFORGE MAP STUDIO v{version}" font="ui\\small_ui" color="#FF6EC6FF" align="center">
\t</widget>
\t<widget name="main_menu/openforge_main_menu" width="640" height="480" flags="pass_unhandled_to_focused_child">
\t\t<on event="created" run="main menu intialize" label="ring_loop"/>
\t\t<on event="back" open="main_menu/quit_select/quit_screen"/>
\t\t<on event="b" open="main_menu/quit_select/quit_screen"/>
\t\t<child widget="main_menu/halo_logo" y="18"/>
\t\t<child widget="main_menu/openforge_subtitle"/>
\t\t<child widget="main_menu/openforge_select_list"/>
\t\t<child widget="main_menu/build_number" x="450" y="454"/>
\t</widget>

\t<widget name="main_menu/openforge_item_edit_map" type="text" width="320" height="33" bitmap="openforge/menu_edit_map">
\t\t<on event="a" run="openforge edit mode select"/>
\t\t<on event="a" run="new game if no plyr profiles" open="main_menu/solo_level_select/solo_level_select_screen" branch="true"/>
\t\t<on event="start" run="openforge edit mode select"/>
\t\t<on event="start" run="new game if no plyr profiles" open="main_menu/solo_level_select/solo_level_select_screen" branch="true"/>
\t\t<on event="left_mouse" run="mouse emit accept event"/>
\t\t<conditional widget="main_menu/new_campaign_creating_profile" if_failed="true"/>
\t</widget>
\t<widget name="main_menu/openforge_item_coop_forge" type="text" width="320" height="33" bitmap="openforge/menu_coop_forge">
\t\t<on event="a" run="openforge coop select"/>
\t\t<on event="a" run="new game if no plyr profiles" open="{coop_screen}" branch="true"/>
\t\t<on event="start" run="openforge coop select"/>
\t\t<on event="start" run="new game if no plyr profiles" open="{coop_screen}" branch="true"/>
\t\t<on event="left_mouse" run="mouse emit accept event"/>
\t\t<conditional widget="main_menu/profile_manager/multiplayer_creating_profile" if_failed="true"/>
\t</widget>
\t<widget name="main_menu/openforge_item_test_map" type="text" width="320" height="33" bitmap="openforge/menu_test_map">
\t\t<on event="a" run="openforge test mode select" open="main_menu/openforge/test_map_screen"/>
\t\t<on event="start" run="openforge test mode select" open="main_menu/openforge/test_map_screen"/>
\t\t<on event="left_mouse" run="mouse emit accept event"/>
\t</widget>
\t<widget name="main_menu/openforge_item_asset_packs" type="text" width="320" height="33" bitmap="openforge/menu_asset_packs">
\t\t<on event="a" open="main_menu/openforge/asset_packs_screen"/>
\t\t<on event="start" open="main_menu/openforge/asset_packs_screen"/>
\t\t<on event="left_mouse" run="mouse emit accept event"/>
\t</widget>
\t<widget name="main_menu/openforge_item_uimap_builder" type="text" width="320" height="33" bitmap="openforge/menu_uimap_builder">
\t\t<on event="a" open="main_menu/openforge/uimap_builder_screen"/>
\t\t<on event="start" open="main_menu/openforge/uimap_builder_screen"/>
\t\t<on event="left_mouse" run="mouse emit accept event"/>
\t</widget>

\t<widget name="main_menu/openforge_select_list" type="column_list" width="640" height="480" flags="pass_unhandled_to_focused_child up_down_tabs_items">
\t\t<child widget="main_menu/openforge_item_edit_map" x="160" y="218"/>
\t\t<child widget="main_menu/openforge_item_coop_forge" x="160" y="252"/>
\t\t<child widget="main_menu/openforge_item_test_map" x="160" y="286"/>
\t\t<child widget="main_menu/openforge_item_asset_packs" x="160" y="320"/>
\t\t<child widget="main_menu/openforge_item_uimap_builder" x="160" y="354"/>
\t\t<child widget="main_menu/main_menu_item_settings" x="192" y="390"/>
\t\t<child widget="main_menu/main_menu_item_quit_game" x="192" y="424"/>
\t</widget>

\t<!-- Co-Op Forge Host/Join Screen (isolated OPENFORGE_NETWORK_VERSION) -->
\t<widget name="main_menu/openforge/header_coop_forge" controller="1" left="35" top="11" width="363" height="59" bitmap="openforge/header_coop_forge">
\t</widget>
\t<widget name="main_menu/openforge/coop_forge_list" type="column_list" width="640" height="480" flags="pass_unhandled_to_focused_child up_down_tabs_items" description="main_menu/multiplayer_type_select/multiplayer_type_list_ext_desc">
\t\t<data input="multiplayer type menu update desc"/>
\t\t<child widget="main_menu/multiplayer_type_select/multiplayer_type_join_item" x="-32" y="78"/>
\t\t<child widget="main_menu/multiplayer_type_select/multiplayer_type_join_internet_item" y="114"/>
\t\t<child widget="main_menu/multiplayer_type_select/multiplayer_type_join_lan_item" y="150"/>
\t\t<child widget="main_menu/multiplayer_type_select/multiplayer_type_join_direct_item" y="186"/>
\t\t<child widget="main_menu/multiplayer_type_select/multiplayer_type_create_item" x="-32" y="226"/>
\t\t<child widget="main_menu/multiplayer_type_select/multiplayer_type_create_internet_item" y="262"/>
\t\t<child widget="main_menu/multiplayer_type_select/multiplayer_type_create_lan_item" y="298"/>
\t\t<child widget="main_menu/multiplayer_type_select/multiplayer_type_button_bar" y="414"/>
\t</widget>
\t<widget name="{coop_screen}" width="640" height="480" flags="pass_unhandled_to_focused_child" bitmap="bitmaps/gradient">
\t\t<on event="created" run="mp type menu initialize"/>
\t\t<on event="b" back="true"/>
\t\t<on event="back" back="true"/>
\t\t<child widget="main_menu/openforge/header_coop_forge"/>
\t\t<child widget="main_menu/openforge/coop_forge_list"/>
\t\t<child widget="main_menu/blueline" x="64" y="222"/>
\t</widget>

\t<!-- Test Map Screen (Vanilla OpenCE Protocol Launcher) -->
\t<widget name="main_menu/openforge/header_test_map" controller="1" left="35" top="11" width="363" height="59" bitmap="openforge/header_test_map">
\t</widget>
\t<widget name="main_menu/openforge/test_map_body" type="text" controller="1" left="68" top="92" width="504" height="90" text="TEST MAP LAUNCHER (VANILLA PROTOCOL)\\nRuns your baked OpenForge map under standard OpenCE networking so friends on vanilla halo.exe can join Solo, Co-Op Invite, or Multiplayer." font="ui\\small_ui" color="#FF6EC6FF">
\t</widget>
\t<widget name="main_menu/openforge/test_solo_item" type="text" width="320" height="33" bitmap="openforge/menu_test_solo">
\t\t<on event="a" run="openforge test solo"/>
\t\t<on event="a" run="new game if no plyr profiles" open="main_menu/solo_level_select/solo_level_select_screen" branch="true"/>
\t\t<on event="start" run="openforge test solo"/>
\t\t<on event="start" run="new game if no plyr profiles" open="main_menu/solo_level_select/solo_level_select_screen" branch="true"/>
\t\t<on event="left_mouse" run="mouse emit accept event"/>
\t\t<conditional widget="main_menu/new_campaign_creating_profile" if_failed="true"/>
\t</widget>
\t<widget name="main_menu/openforge/test_coop_item" type="text" width="320" height="33" bitmap="openforge/menu_test_coop">
\t\t<on event="a" run="openforge test coop"/>
\t\t<on event="a" run="port coop begin" open="main_menu/multiplayer_type_select/coop/player_2_profile_screen" branch="true"/>
\t\t<on event="start" run="openforge test coop"/>
\t\t<on event="start" run="port coop begin" open="main_menu/multiplayer_type_select/coop/player_2_profile_screen" branch="true"/>
\t\t<on event="left_mouse" run="mouse emit accept event"/>
\t\t<conditional widget="main_menu/profile_manager/multiplayer_creating_profile" if_failed="true"/>
\t</widget>
\t<widget name="main_menu/openforge/test_mp_item" type="text" width="320" height="33" bitmap="openforge/menu_test_mp">
\t\t<on event="a" run="openforge test mp"/>
\t\t<on event="a" run="new game if no plyr profiles" open="main_menu/multiplayer_type_select/multiplayer_type_select_screen" branch="true"/>
\t\t<on event="start" run="openforge test mp"/>
\t\t<on event="start" run="new game if no plyr profiles" open="main_menu/multiplayer_type_select/multiplayer_type_select_screen" branch="true"/>
\t\t<on event="left_mouse" run="mouse emit accept event"/>
\t\t<conditional widget="main_menu/profile_manager/multiplayer_creating_profile" if_failed="true"/>
\t</widget>
\t<widget name="main_menu/openforge/test_map_bar" type="column_list" width="640" height="28" flags="pass_unhandled_to_focused_child left_right_tabs_items">
\t\t<child widget="common_button_back" x="510" y="1"/>
\t</widget>
\t<widget name="main_menu/openforge/test_map_list" type="column_list" width="640" height="480" flags="pass_unhandled_to_focused_child up_down_tabs_items">
\t\t<child widget="main_menu/openforge/test_solo_item" x="160" y="210"/>
\t\t<child widget="main_menu/openforge/test_coop_item" x="160" y="250"/>
\t\t<child widget="main_menu/openforge/test_mp_item" x="160" y="290"/>
\t\t<child widget="main_menu/openforge/test_map_bar" y="414"/>
\t</widget>
\t<widget name="main_menu/openforge/test_map_screen" width="640" height="480" flags="pass_unhandled_to_focused_child" bitmap="bitmaps/gradient">
\t\t<on event="b" run="openforge edit mode select" back="true"/>
\t\t<on event="back" run="openforge edit mode select" back="true"/>
\t\t<child widget="main_menu/openforge/header_test_map"/>
\t\t<child widget="main_menu/openforge/test_map_body"/>
\t\t<child widget="main_menu/openforge/test_map_list"/>
\t</widget>

\t<!-- Asset Packs Placeholder Screen (Phase 6) -->
\t<widget name="main_menu/openforge/header_asset_packs" controller="1" left="35" top="11" width="363" height="59" bitmap="openforge/header_asset_packs">
\t</widget>
\t<widget name="main_menu/openforge/asset_packs_body" type="text" controller="1" left="68" top="110" width="504" height="220" text="COMMUNITY ASSET PACK VAULT\\n\\nBrowse, verify SHA-256 hashes, and install curated community asset packs from GitHub.\\n\\nScheduled for Phase 6." font="ui\\large_ui" color="#FF6EC6FF">
\t</widget>
\t<widget name="main_menu/openforge/asset_packs_screen" width="640" height="480" flags="pass_unhandled_to_focused_child" bitmap="bitmaps/gradient">
\t\t<on event="b" back="true"/>
\t\t<on event="back" back="true"/>
\t\t<child widget="main_menu/openforge/header_asset_packs"/>
\t\t<child widget="main_menu/openforge/asset_packs_body"/>
\t\t<child widget="main_menu/openforge/test_map_bar" y="414"/>
\t</widget>

\t<!-- UI.Map Scene Builder Placeholder Screen (Phase 5) -->
\t<widget name="main_menu/openforge/header_uimap_builder" controller="1" left="35" top="11" width="363" height="59" bitmap="openforge/header_uimap_builder">
\t</widget>
\t<widget name="main_menu/openforge/uimap_builder_body" type="text" controller="1" left="68" top="110" width="504" height="220" text="UI.MAP SCENE &amp; MENU BUILDER\\n\\nCustomize the Halo CE main menu backdrop, flythrough camera spline, sky, lighting, and scenery, then export a vanilla ui.map.\\n\\nScheduled for Phase 5." font="ui\\large_ui" color="#FF6EC6FF">
\t</widget>
\t<widget name="main_menu/openforge/uimap_builder_screen" width="640" height="480" flags="pass_unhandled_to_focused_child" bitmap="bitmaps/gradient">
\t\t<on event="b" back="true"/>
\t\t<on event="back" back="true"/>
\t\t<child widget="main_menu/openforge/header_uimap_builder"/>
\t\t<child widget="main_menu/openforge/uimap_builder_body"/>
\t\t<child widget="main_menu/openforge/test_map_bar" y="414"/>
\t</widget>
</menus>
'''


def main() -> None:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    generated = [XML_REL]
    generated += render_menu_button("EDIT MAP", "menu_edit_map")
    generated += render_menu_button("CO-OP FORGE", "menu_coop_forge")
    generated += render_menu_button("TEST MAP", "menu_test_map")
    generated += render_menu_button("ASSET PACKS", "menu_asset_packs")
    generated += render_menu_button("UI.MAP BUILDER", "menu_uimap_builder")
    generated += render_menu_button("SOLO TEST", "menu_test_solo")
    generated += render_menu_button("CO-OP HOST (VANILLA)", "menu_test_coop")
    generated += render_menu_button("MULTIPLAYER TEST", "menu_test_mp")
    generated.append(render_header("EDIT MAP", "header_edit_map.png"))
    generated.append(render_header("CO-OP FORGE", "header_coop_forge.png"))
    generated.append(render_header("TEST MAP", "header_test_map.png"))
    generated.append(render_header("ASSET PACKS", "header_asset_packs.png"))
    generated.append(render_header("UI.MAP BUILDER", "header_uimap_builder.png"))

    XML_PATH.write_text(build_xml(read_version()), encoding="utf-8")

    data = json.loads(MENUS_JSON.read_text(encoding="utf-8"))
    files = list(data["files"])
    for rel in generated:
        if rel not in files:
            files.append(rel)
    data["files"] = files
    MENUS_JSON.write_text(json.dumps(data, indent=1) + "\n", encoding="utf-8")
    print(f"Generated {len(generated)} OpenForge menu assets and updated {MENUS_JSON}")


if __name__ == "__main__":
    main()
