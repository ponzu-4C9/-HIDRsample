"""Relative mouse control through CTRL; firmware versions do not gate connection."""
from .client import MouseController, CommandError, CommandTimeout

__all__ = ['MouseController', 'CommandError', 'CommandTimeout']
