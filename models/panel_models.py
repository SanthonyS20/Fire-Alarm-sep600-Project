from pydantic import BaseModel
from typing import List


class PanelSignal(BaseModel):
    type: str
    source: str
    message: str


class PanelState(BaseModel):
    status: str = "Normal"
    silenced: bool = False
    trouble: bool = False
    supervisory: bool = False
    sprinkler_valve_tamper: bool = False
    active_signals: List[PanelSignal] = []
    event_count: int = 0