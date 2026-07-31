from pydantic import BaseModel
from typing import List, Literal


class Point(BaseModel):
    x: float
    y: float


class RoomPolygon(BaseModel):
    points: List[Point]


class RoomMeta(BaseModel):
    id: str
    name: str
    floor: str
    type: Literal["living", "kitchen", "hall", "bedroom", "bathroom", "stairs", "utility"]


class RoomGeometry(BaseModel):
    length_m: float
    width_m: float
    height_m: float
    area_m2: float
    volume_m3: float
    polygon: RoomPolygon
    label_anchor: Point
    sensor_anchor: Point


class OpeningGeometry(BaseModel):
    id: str
    from_room: str
    to_room: str
    kind: Literal["door", "window", "vent"]
    width_m: float
    height_m: float
    sill_height_m: float = 0.0
    is_open: bool = True
    segment: List[Point]

    placement_point: Point | None = None
    wall_side: Literal["from_room", "to_room", "center"] = "center"
    swing_direction: Literal["inward", "outward", "left", "right", "unknown"] = "unknown"
    normal_hint: Point | None = None
    offset_m: float = 0.0
    visual_room: str | None = None


class FloorSchema(BaseModel):
    id: str
    name: str
    outline: RoomPolygon
    room_ids: List[str]
    opening_ids: List[str]


class HouseSchema(BaseModel):
    id: str
    name: str
    units: str = "m"
    floors: List[FloorSchema]