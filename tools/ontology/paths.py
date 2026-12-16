"""Resolve the tooling and Turtle sources independently of the caller's cwd."""

from pathlib import Path

TOOLS = Path(__file__).resolve().parent
REPO = TOOLS.parents[1]
ONTOLOGY = REPO / "ontology"
