"""OpenForge build definitions and symbol-isolation configuration (port/openforge)."""

from pathlib import Path
from typing import Dict, List

OPENFORGE_DIR = Path("port/openforge")
OPENFORGE_NET_OVERRIDE = OPENFORGE_DIR / "include" / "openforge_net_override.h"

# Populated incrementally as Phase 1/2 Forge hook modules are enabled.
OPENFORGE_OBJCOPY_REDEFINES: Dict[str, List[str]] = {}

OPENFORGE_NET_OVERRIDE_SOURCES = {
    "source/networking/network_server_message_handler.c",
    "source/networking/network_client_manager.c",
    "port/linux/game/menu_functions.c",
    "port/linux/src/p2p_lobby.c",
}


def openforge_sources() -> List[Path]:
    src_dir = OPENFORGE_DIR / "src"
    if not src_dir.is_dir():
        return []
    return sorted(src_dir.glob("*.c"))


def openforge_cflags(game_cflags: str, zlib_dir: Path) -> str:
    return f"{game_cflags} -I{OPENFORGE_DIR / 'include'} -I{zlib_dir} -DOPENFORGE_BUILD=1"


def openforge_configure_inputs() -> List[Path]:
    inputs = [Path(__file__), OPENFORGE_DIR / "include", OPENFORGE_DIR / "src"]
    return inputs
