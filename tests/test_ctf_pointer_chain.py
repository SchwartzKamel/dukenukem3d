"""G2 (POINTER_CHAIN, flag 6) — multi-level pointer / heap indirection.

Every other flag (0-5) is solvable from a published *static* address. This one is
not: the engine allocates a `ctf_keyholder` struct on the heap and publishes only
the address of the *pointer* to it. Capturing flag 6 requires reading that pointer,
following it to the heap struct, and writing CTF_CHAIN_MAGIC (0x00C0FFEE) into
`->lock` at offset 4 — the canonical Cheat-Engine multi-level pointer-scan skill
that defeats the published-address shortcut. The e2e solver does exactly that; this
asserts it captures. Windows-only (WriteProcessMemory). Hack-gated by construction
(the lock starts 0 and nothing in normal play sets it — see test_flag_provenance.py
for the fire-only=0 guard).
"""
import sys
from pathlib import Path

import pytest

PROJECT_ROOT = Path(__file__).resolve().parent.parent


@pytest.mark.playtest
@pytest.mark.serial
@pytest.mark.slow
def test_pointer_chain_flag_via_heap_indirection():
    if sys.platform != "win32":
        pytest.skip("solve harness is Windows-only (WriteProcessMemory)")
    sys.path.insert(0, str(PROJECT_ROOT / "tools"))
    try:
        import e2e_solve_flags as solver
    except ImportError as exc:
        pytest.skip(f"harness import failed: {exc}")
    if solver._resolve_binary() is None:
        pytest.skip("duke3d.exe not built")
    if not (PROJECT_ROOT / "DUKE3D.GRP").is_file():
        pytest.skip("DUKE3D.GRP not generated")

    captured = solver.solve([6], verbose=True)
    assert captured.get(6), "Flag 6 (pointer chain via ctf_keyholder heap indirection) was not captured"
