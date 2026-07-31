from models.panel_models import PanelState, PanelSignal
from models.simulation_models import (
    RoomSimulation,
    FuelState,
    LayerState,
    AlarmState,
    PredictionState,
)
from data.prototype_house import HOUSE_SCHEMA, ROOM_METAS, ROOM_GEOMETRIES, OPENINGS


def build_initial_rooms():
    rooms = {}

    for room_id, meta in ROOM_METAS.items():
        geometry = ROOM_GEOMETRIES[room_id]

        rooms[room_id] = RoomSimulation(
            room_id=room_id,
            meta_name=meta.name,
            floor=meta.floor,
            room_type=meta.type,
            area_m2=geometry.area_m2,
            volume_m3=geometry.volume_m3,
            fuel=FuelState(
                primary_fuel="generic_household",
                fuel_load_density_mj_m2=420 if meta.type != "kitchen" else 550,
                ignition_temp_c=300 if meta.type != "kitchen" else 320,
                hrr_max_kw=1800 if meta.type != "kitchen" else 2500,
            ),
            state=LayerState(
                lower_layer_mass_kg=geometry.volume_m3 * 1.2,
                lower_layer_volume_m3=geometry.volume_m3,
                interface_height_m=geometry.height_m,
            ),
            alarm=AlarmState(
                detector_id=f"sd_{room_id}_01",
                detector_type="smoke",
            ),
            prediction=PredictionState(),
        )

    return rooms


def build_adjacency():
    adjacency = {}

    for opening in OPENINGS.values():
        adjacency.setdefault(opening.from_room, []).append(opening.to_room)
        adjacency.setdefault(opening.to_room, []).append(opening.from_room)

    return adjacency


def build_initial_state():
    return {
        "schema_version": 2,
        "sim": {
            "time_s": 0.0,
            "dt_s": 1.0,
            "ambient_temp_c": 21.0,
            "ambient_pressure_pa": 101325.0,
            "running": True,
            "scenario_name": "Prototype house baseline"
        },
        "panel": PanelState(),
        "house": HOUSE_SCHEMA,
        "room_metas": ROOM_METAS,
        "room_geometries": ROOM_GEOMETRIES,
        "openings": OPENINGS,
        "adjacency": build_adjacency(),
        "rooms": build_initial_rooms(),
        "prediction": {
            "next_room_candidates": [],
            "most_likely_next_room": None,
            "estimated_spread_time_s": None
        },
        "history": {
            "time_s": []
        },
        "events": [
            {
                "time_s": 0.0,
                "type": "system",
                "severity": "info",
                "message": "Simulation initialized"
            }
        ]
    }


def add_event(system_state, message, event_type="system", severity="info"):
    system_state["events"].insert(0, {
        "time_s": system_state["sim"]["time_s"],
        "type": event_type,
        "severity": severity,
        "message": message
    })
    system_state["events"] = system_state["events"][:50]


def update_panel(system_state):
    panel = system_state["panel"]
    rooms = system_state["rooms"].values()

    any_alarm = any(
        room.alarm.detector_status == "Alarm" or room.alarm.manual_pull_station
        for room in rooms
    )
    any_trouble = any(room.alarm.offline or room.alarm.trouble for room in rooms)
    any_supervisory = panel.sprinkler_valve_tamper

    panel.trouble = any_trouble
    panel.supervisory = any_supervisory
    panel.active_signals = []

    if any_alarm:
        panel.status = "Alarm"
    elif any_trouble:
        panel.status = "Trouble"
    elif any_supervisory:
        panel.status = "Supervisory"
    else:
        panel.status = "Normal"
        panel.silenced = False

    if any_alarm:
        panel.active_signals.append(
            PanelSignal(type="alarm", source="system", message="One or more rooms in alarm")
        )
    if any_trouble:
        panel.active_signals.append(
            PanelSignal(type="trouble", source="system", message="One or more devices offline or faulted")
        )
    if any_supervisory:
        panel.active_signals.append(
            PanelSignal(type="supervisory", source="sprinkler", message="Sprinkler valve tamper active")
        )

    panel.event_count = len(system_state["events"])