"""Rigid mech conversion. Inputs are read-only; exports belong in a fresh directory."""

from .core import convert
from .data import ConversionError

__all__ = ["ConversionError", "convert"]
