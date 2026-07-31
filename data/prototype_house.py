from models.house_schema import (
    HouseSchema,
    FloorSchema,
    RoomMeta,
    RoomGeometry,
    OpeningGeometry,
    RoomPolygon,
    Point,
)


HOUSE_SCHEMA = HouseSchema(
    id="house_01",
    name="Prototype House",
    floors=[
        FloorSchema(
            id="ground",
            name="Ground Floor",
            outline=RoomPolygon(
                points=[
                    Point(x=0, y=0),
                    Point(x=12, y=0),
                    Point(x=12, y=8),
                    Point(x=0, y=8),
                ]
            ),
            room_ids=["living", "kitchen", "hall", "bedroom_1", "bedroom_2", "bath"],
            opening_ids=[
                "door_living_hall",
                "door_kitchen_hall",
                "door_hall_bed1",
                "door_hall_bed2",
                "door_hall_bath",
            ],
        )
    ],
)


ROOM_METAS = {
    "living": RoomMeta(id="living", name="Living Room", floor="ground", type="living"),
    "kitchen": RoomMeta(id="kitchen", name="Kitchen", floor="ground", type="kitchen"),
    "hall": RoomMeta(id="hall", name="Hallway", floor="ground", type="hall"),
    "bedroom_1": RoomMeta(id="bedroom_1", name="Bedroom 1", floor="ground", type="bedroom"),
    "bedroom_2": RoomMeta(id="bedroom_2", name="Bedroom 2", floor="ground", type="bedroom"),
    "bath": RoomMeta(id="bath", name="Bathroom", floor="ground", type="bathroom"),
}


ROOM_GEOMETRIES = {
    "living": RoomGeometry(
        length_m=4.0,
        width_m=3.8,
        height_m=2.5,
        area_m2=15.2,
        volume_m3=38.0,
        polygon=RoomPolygon(points=[
            Point(x=0.0, y=0.0), Point(x=4.0, y=0.0), Point(x=4.0, y=3.8), Point(x=0.0, y=3.8)
        ]),
        label_anchor=Point(x=2.0, y=1.9),
        sensor_anchor=Point(x=3.4, y=0.6),
    ),
    "kitchen": RoomGeometry(
        length_m=4.0,
        width_m=3.8,
        height_m=2.5,
        area_m2=15.2,
        volume_m3=38.0,
        polygon=RoomPolygon(points=[
            Point(x=4.0, y=0.0), Point(x=8.0, y=0.0), Point(x=8.0, y=3.8), Point(x=4.0, y=3.8)
        ]),
        label_anchor=Point(x=6.0, y=1.9),
        sensor_anchor=Point(x=7.4, y=0.6),
    ),
    "hall": RoomGeometry(
        length_m=8.0,
        width_m=1.6,
        height_m=2.5,
        area_m2=12.8,
        volume_m3=32.0,
        polygon=RoomPolygon(points=[
            Point(x=2.0, y=3.8), Point(x=10.0, y=3.8), Point(x=10.0, y=5.4), Point(x=2.0, y=5.4)
        ]),
        label_anchor=Point(x=6.0, y=4.6),
        sensor_anchor=Point(x=9.2, y=4.1),
    ),
    "bedroom_1": RoomGeometry(
        length_m=3.0,
        width_m=2.6,
        height_m=2.5,
        area_m2=7.8,
        volume_m3=19.5,
        polygon=RoomPolygon(points=[
            Point(x=2.0, y=5.4), Point(x=5.0, y=5.4), Point(x=5.0, y=8.0), Point(x=2.0, y=8.0)
        ]),
        label_anchor=Point(x=3.5, y=6.7),
        sensor_anchor=Point(x=4.4, y=5.9),
    ),
    "bedroom_2": RoomGeometry(
        length_m=4.0,
        width_m=2.6,
        height_m=2.5,
        area_m2=10.4,
        volume_m3=26.0,
        polygon=RoomPolygon(points=[
            Point(x=5.0, y=5.4), Point(x=9.0, y=5.4), Point(x=9.0, y=8.0), Point(x=5.0, y=8.0)
        ]),
        label_anchor=Point(x=7.0, y=6.7),
        sensor_anchor=Point(x=8.4, y=5.9),
    ),
    "bath": RoomGeometry(
        length_m=3.0,
        width_m=2.2,
        height_m=2.5,
        area_m2=6.6,
        volume_m3=16.5,
        polygon=RoomPolygon(points=[
            Point(x=9.0, y=5.4), Point(x=12.0, y=5.4), Point(x=12.0, y=7.6), Point(x=9.0, y=7.6)
        ]),
        label_anchor=Point(x=10.5, y=6.5),
        sensor_anchor=Point(x=11.3, y=5.9),
    ),
}


OPENINGS = {
    "door_living_hall": OpeningGeometry(
        id="door_living_hall",
        from_room="living",
        to_room="hall",
        kind="door",
        width_m=0.9,
        height_m=2.0,
        is_open=True,
        segment=[Point(x=3.0, y=3.8), Point(x=3.9, y=3.8)],
        placement_point=Point(x=3.45, y=3.8),
        wall_side="from_room",
        swing_direction="unknown",
        normal_hint=Point(x=0.0, y=-1.0),
        offset_m=0.02,
        visual_room="hall",
    ),
    "door_kitchen_hall": OpeningGeometry(
        id="door_kitchen_hall",
        from_room="kitchen",
        to_room="hall",
        kind="door",
        width_m=0.9,
        height_m=2.0,
        is_open=True,
        segment=[Point(x=4.1, y=3.8), Point(x=5.0, y=3.8)],
        placement_point=Point(x=4.55, y=3.8),
        wall_side="from_room",
        swing_direction="unknown",
        normal_hint=Point(x=0.0, y=-1.0),
        offset_m=0.02,
        visual_room="hall",
    ),
    "door_hall_bed1": OpeningGeometry(
        id="door_hall_bed1",
        from_room="hall",
        to_room="bedroom_1",
        kind="door",
        width_m=0.9,
        height_m=2.0,
        is_open=False,
        segment=[Point(x=2.6, y=5.4), Point(x=3.5, y=5.4)],
        placement_point=Point(x=3.05, y=5.4),
        wall_side="from_room",
        swing_direction="left",
        normal_hint=Point(x=0.0, y=1.0),
        offset_m=0.02,
        visual_room="bedroom_1",
    ),
    "door_hall_bed2": OpeningGeometry(
        id="door_hall_bed2",
        from_room="hall",
        to_room="bedroom_2",
        kind="door",
        width_m=0.9,
        height_m=2.0,
        is_open=True,
        segment=[Point(x=6.0, y=5.4), Point(x=6.9, y=5.4)],
        placement_point=Point(x=6.45, y=5.4),
        wall_side="from_room",
        swing_direction="unknown",
        normal_hint=Point(x=0.0, y=1.0),
        offset_m=0.02,
        visual_room="bedroom_2",
    ),
    "door_hall_bath": OpeningGeometry(
        id="door_hall_bath",
        from_room="hall",
        to_room="bath",
        kind="door",
        width_m=0.8,
        height_m=2.0,
        is_open=False,
        segment=[Point(x=9.0, y=5.8), Point(x=9.0, y=6.6)],
        placement_point=Point(x=9.0, y=6.2),
        wall_side="from_room",
        swing_direction="right",
        normal_hint=Point(x=1.0, y=0.0),
        offset_m=0.02,
        visual_room="bath",
    ),
}