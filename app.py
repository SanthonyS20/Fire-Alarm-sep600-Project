# AI-assisted documentation:
# The fire scenario preset table and narrative around "small/medium/big"
# events were drafted with AI assistance to keep the UI options and
# backend parameters in sync. The specific HRR values and curves were
# chosen and validated by the developer against course requirements.

import asyncio
import json
import logging
import os
import subprocess
import threading
import time
import winsound  # Windows-only sound API

from pathlib import Path

from fastapi import FastAPI, Request
from fastapi.responses import HTMLResponse, StreamingResponse
from fastapi.staticfiles import StaticFiles
from fastapi.templating import Jinja2Templates
from pydantic import BaseModel

from services.state_manager import build_initial_state, add_event, update_panel
from services.simulation_engine import simulation_step, ignite_room

logger = logging.getLogger(__name__)
logging.basicConfig(level=logging.INFO)
logger.setLevel(logging.INFO)
print("DEBUG: app.py imported")

app = FastAPI()

app.mount("/static", StaticFiles(directory="static"), name="static")
templates = Jinja2Templates(directory="templates")

system_state = build_initial_state()
state_lock = asyncio.Lock()

MOTOR_BRIDGE_PORT = os.getenv("MOTOR_BRIDGE_PORT", "COM4")
MOTOR_BRIDGE_BAUD = int(os.getenv("MOTOR_BRIDGE_BAUD", "115200"))
MOTOR_BRIDGE_MODE = os.getenv("MOTOR_BRIDGE_MODE", "serial").lower()
HALL_ROOM_ID = "hall"
_last_hall_alarm_state = None

logger.info(
    "Motor bridge configured: port=%s baud=%s mode=%s hall_room_id=%s",
    MOTOR_BRIDGE_PORT,
    MOTOR_BRIDGE_BAUD,
    MOTOR_BRIDGE_MODE,
    HALL_ROOM_ID,
)

class ActionRequest(BaseModel):
    action: str
    room_id: str | None = None
    opening_id: str | None = None
    fire_size: str | None = None
    growth_curve: str | None = None
    ignition_x: float | None = None
    ignition_y: float | None = None


def get_room(room_id: str):
    return system_state["rooms"].get(room_id)


def get_opening(opening_id: str):
    return system_state["openings"].get(opening_id)


def serialize_point(point):
    return {
        "x": point.x,
        "y": point.y,
    }


def serialize_polygon(polygon):
    return [serialize_point(point) for point in polygon.points]


def clamp_point_to_room(room_id: str, x: float | None, y: float | None):
    geometry = system_state["room_geometries"][room_id]
    polygon = geometry.polygon.points

    xs = [p.x for p in polygon]
    ys = [p.y for p in polygon]

    min_x, max_x = min(xs), max(xs)
    min_y, max_y = min(ys), max(ys)

    if x is None or y is None:
        return geometry.label_anchor.x, geometry.label_anchor.y

    clamped_x = max(min_x + 10, min(max_x - 10, x))
    clamped_y = max(min_y + 10, min(max_y - 10, y))
    return clamped_x, clamped_y


def configure_fire_scenario(
    room_id: str,
    fire_size: str | None = None,
    growth_curve: str | None = None,
    ignition_x: float | None = None,
    ignition_y: float | None = None,
):
    room = get_room(room_id)
    if not room or room.alarm.offline:
        return False

    presets = {
        "small": {
            "hrr_max_kw": 400.0,
            "growth_curve": "t_squared_slow",
        },
        "medium": {
            "hrr_max_kw": 1500.0,
            "growth_curve": "t_squared_medium",
        },
        "big": {
            "hrr_max_kw": 4000.0,
            "growth_curve": "t_squared_fast",
        },
    }

    chosen_size = (fire_size or "medium").lower()
    preset = presets.get(chosen_size, presets["medium"])

    room.fuel.hrr_max_kw = preset["hrr_max_kw"]
    room.fuel.growth_curve = growth_curve or preset["growth_curve"]
    room.fuel.scenario_size = chosen_size

    x, y = clamp_point_to_room(room_id, ignition_x, ignition_y)
    room.fuel.ignition_x = x
    room.fuel.ignition_y = y

    return True


def build_frontend_room(room_id: str, room):
    geometry = system_state["room_geometries"][room_id]

    if room.alarm.offline:
        display_status = "Offline"
    elif (
        room.alarm.manual_pull_station
        or room.alarm.detector_status == "Alarm"
        or room.alarm.heat_detector_status == "Alarm"
    ):
        display_status = "Alarm"
    elif room.prediction.ignition_risk >= 0.7:
        display_status = "High Risk"
    elif room.prediction.ignition_risk >= 0.35:
        display_status = "Smoke"
    else:
        display_status = "Normal"

    return {
        "id": room.room_id,
        "name": room.meta_name,
        "type": room.room_type,
        "floor": room.floor,
        "display_status": display_status,
        "geometry": {
            "area_m2": room.area_m2,
            "volume_m3": room.volume_m3,
            "polygon": serialize_polygon(geometry.polygon),
            "label_anchor": serialize_point(geometry.label_anchor),
            "sensor_anchor": serialize_point(geometry.sensor_anchor),
            "height_m": geometry.height_m,
        },
        "fuel": room.fuel.model_dump(),
        "state": room.state.model_dump(),
        "alarm": room.alarm.model_dump(),
        "prediction": room.prediction.model_dump(),
    }


def build_frontend_opening(opening_id: str, opening):
    return {
        "id": opening.id,
        "from_room": opening.from_room,
        "to_room": opening.to_room,
        "kind": opening.kind,
        "width_m": opening.width_m,
        "height_m": opening.height_m,
        "sill_height_m": opening.sill_height_m,
        "is_open": opening.is_open,
        "segment": [serialize_point(point) for point in opening.segment],
    }


def build_frontend_state():
    panel = system_state["panel"]

    floors = []
    for floor in system_state["house"].floors:
        floors.append(
            {
                "id": floor.id,
                "name": floor.name,
                "outline": serialize_polygon(floor.outline),
                "room_ids": floor.room_ids,
                "opening_ids": floor.opening_ids,
            }
        )

    rooms = [
        build_frontend_room(room_id, room)
        for room_id, room in system_state["rooms"].items()
    ]

    openings = [
        build_frontend_opening(opening_id, opening)
        for opening_id, opening in system_state["openings"].items()
    ]

    return {
        "schema_version": system_state["schema_version"],
        "sim": dict(system_state["sim"]),
        "panel": panel.model_dump(),
        "house": {
            "id": system_state["house"].id,
            "name": system_state["house"].name,
            "units": system_state["house"].units,
            "floors": floors,
        },
        "rooms": rooms,
        "openings": openings,
        "adjacency": system_state["adjacency"],
        "prediction": system_state["prediction"],
        "events": system_state["events"],
    }


_serial_connection = None

# Sound state for PC alarm
_beep_active = False
_beep_thread = None

def _ensure_serial_connection():
    global _serial_connection
    if MOTOR_BRIDGE_MODE != "serial":
        return None

    if _serial_connection is None or not getattr(_serial_connection, "is_open", False):
        import serial
        _serial_connection = serial.Serial(
            MOTOR_BRIDGE_PORT,
            MOTOR_BRIDGE_BAUD,
            timeout=1,
            write_timeout=1,
        )

    return _serial_connection

def _beep_loop():
    global _beep_active
    while _beep_active:
        winsound.Beep(1000, 300)  # 1000 Hz, 300 ms
        time.sleep(0.05)


def start_beep():
    global _beep_active, _beep_thread
    if _beep_active:
        return  # already beeping
    _beep_active = True
    _beep_thread = threading.Thread(target=_beep_loop, daemon=True)
    _beep_thread.start()
    logger.info("PC alarm beep started")


def stop_beep():
    global _beep_active
    if not _beep_active:
        return
    _beep_active = False
    logger.info("PC alarm beep stop requested")
    # small delay so current Beep can finish
    time.sleep(0.4)

def _serial_listener_loop():
    """
    Background thread: listens on MOTOR_BRIDGE_PORT for MCU debug lines.
    Currently logs lines but does not control PC sound; sound is driven
    directly by hall alarm state in update_hall_motor_bridge().
    """
    ser = _ensure_serial_connection()
    if ser is None:
        logger.warning("Serial listener: no connection available")
        return

    logger.info("Serial listener running on %s at %s baud", MOTOR_BRIDGE_PORT, MOTOR_BRIDGE_BAUD)

    try:
        while True:
            try:
                raw = ser.readline()
            except Exception as exc:
                logger.exception("Serial listener read failed: %s", exc)
                break

            if not raw:
                continue

            line = raw.decode("utf-8", errors="ignore").strip()
            logger.info("Serial listener received: %s", line)

            # If you later add HallAlarm: ON/OFF prints in C, you could
            # react to them here instead of update_hall_motor_bridge:
            #
            # if "HallAlarm: ON" in line:
            #     start_beep()
            # if "HallAlarm: OFF" in line:
            #     stop_beep()

    finally:
        logger.info("Serial listener exiting")
        # Ensure any ongoing PC beep is stopped
        stop_beep()

def send_motor_command(command: str):
    global _serial_connection
    logger.info("Sending motor command: %s", command)

    if MOTOR_BRIDGE_MODE == "serial":
        try:
            ser = _ensure_serial_connection()
            if ser is None:
                logger.warning("Serial connection unavailable")
                return
            ser.write((command + "\n").encode("utf-8"))
            ser.flush()
        except Exception as exc:
            logger.exception("Failed to send motor command: %s", exc)
            try:
                if _serial_connection is not None:
                    _serial_connection.close()
            finally:
                _serial_connection = None

    elif MOTOR_BRIDGE_MODE == "subprocess":
        try:
            subprocess.run(["motor_bridge.exe", command], check=False)
        except Exception as exc:
            logger.exception("Failed to run motor bridge command: %s", exc)
    else:
        logger.warning("MOTOR_BRIDGE_MODE=%s is not supported", MOTOR_BRIDGE_MODE)

def get_hall_alarm_active():
    hall = system_state["rooms"].get(HALL_ROOM_ID)
    if not hall:
        return False
    return bool(
        hall.alarm.manual_pull_station
        or hall.alarm.detector_status == "Alarm"
        or hall.alarm.heat_detector_status == "Alarm"
    )

def get_overall_status() -> str:
    """
    Returns one of: 'STATUS_NORMAL', 'STATUS_WARNING', 'STATUS_ALARM'
    based on panel state and hallway conditions.
    """
    panel = system_state["panel"]
    hall = system_state["rooms"].get(HALL_ROOM_ID)

    # Alarm has highest priority: hall alarm active
    if get_hall_alarm_active():
        return "STATUS_ALARM"

    # Warning conditions: panel not Normal, or hall high risk/smoke
    warning = False

    # Panel Trouble or Supervisory
    if panel.status in ("Trouble", "Supervisory"):
        warning = True

    # Hall room prediction indicates smoke/high risk
    if hall:
        # Match your frontend status thresholds:
        # Smoke: ignition_risk >= 0.35
        # High Risk: ignition_risk >= 0.7
        if hall.prediction.ignition_risk >= 0.35:
            warning = True

    if warning:
        return "STATUS_WARNING"

    # Otherwise, system is normal
    return "STATUS_NORMAL"

def update_hall_motor_bridge():
    global _last_hall_alarm_state
    current_state = get_hall_alarm_active()

    logger.info(
        "Hall bridge state: current=%s previous=%s",
        current_state,
        _last_hall_alarm_state,
    )

    # Send FIRE_ON/FIRE_OFF to MCU on first run or when state changes
    if _last_hall_alarm_state is None:
        _last_hall_alarm_state = current_state
        send_motor_command("FIRE_ON" if current_state else "FIRE_OFF")
    elif current_state != _last_hall_alarm_state:
        send_motor_command("FIRE_ON" if current_state else "FIRE_OFF")
        _last_hall_alarm_state = current_state

    # Drive PC sound based on hallway alarm state
    if current_state:
        # Hall alarm is ON: start continuous beep
        start_beep()
        logger.info("PC alarm beep started (hall alarm ON)")
    else:
        # Hall alarm is OFF: stop beep
        stop_beep()
        logger.info("PC alarm beep stopped (hall alarm OFF)")

def refresh_derived_state():
    update_top_prediction()
    update_panel(system_state)
    update_hall_motor_bridge()

    # New: send overall status to MCU
    #status_cmd = get_overall_status()
    #send_motor_command(status_cmd)


def reset_simulation_state():
    global system_state, _last_hall_alarm_state
    system_state = build_initial_state()
    _last_hall_alarm_state = None
    refresh_derived_state()


def toggle_room_offline(room_id: str):
    room = get_room(room_id)
    if not room:
        return

    room.alarm.offline = not room.alarm.offline

    if room.alarm.offline:
        room.fuel.burning = False
        room.alarm.manual_pull_station = False
        add_event(
            system_state,
            f"{room.meta_name} detector disconnected",
            event_type="device",
            severity="warning",
        )
    else:
        add_event(
            system_state,
            f"{room.meta_name} detector restored",
            event_type="device",
            severity="info",
        )


def activate_pull_station(room_id: str | None):
    if room_id:
        room = get_room(room_id)
        if not room:
            return
        room.alarm.manual_pull_station = True
        add_event(
            system_state,
            f"Manual pull station activated in {room.meta_name}",
            event_type="alarm",
            severity="critical",
        )
    else:
        hall = get_room(HALL_ROOM_ID)
        if hall:
            hall.alarm.manual_pull_station = True
            add_event(
                system_state,
                "Manual pull station activated in Hallway",
                event_type="alarm",
                severity="critical",
            )


def toggle_supervisory():
    panel = system_state["panel"]
    panel.sprinkler_valve_tamper = not panel.sprinkler_valve_tamper

    if panel.sprinkler_valve_tamper:
        add_event(
            system_state,
            "Sprinkler valve tamper supervisory activated",
            event_type="supervisory",
            severity="warning",
        )
    else:
        add_event(
            system_state,
            "Sprinkler valve tamper restored",
            event_type="supervisory",
            severity="info",
        )


def toggle_opening(opening_id: str):
    opening = get_opening(opening_id)
    if not opening:
        return

    opening.is_open = not opening.is_open

    state_text = "opened" if opening.is_open else "closed"
    add_event(
        system_state,
        f"{opening.kind.title()} {opening.id} {state_text}",
        event_type="opening",
        severity="info",
    )


def silence_panel():
    system_state["panel"].silenced = True
    add_event(system_state, "Panel silenced", event_type="panel", severity="info")


def update_top_prediction():
    candidates = []

    for room in system_state["rooms"].values():
        if not room.fuel.burning:
            continue

        for neighbor_id in system_state["adjacency"].get(room.room_id, []):
            neighbor = system_state["rooms"][neighbor_id]

            connected_openings = [
                op
                for op in system_state["openings"].values()
                if (
                    (op.from_room == room.room_id and op.to_room == neighbor_id)
                    or (op.to_room == room.room_id and op.from_room == neighbor_id)
                )
            ]

            any_open = any(op.is_open for op in connected_openings)
            opening_bonus = 1.0 if any_open else 0.2
            source_temp_factor = max(0.0, (room.state.upper_temp_c - 21.0) / 200.0)
            source_smoke_factor = min(1.0, room.state.smoke_mass_kg / 5.0)
            target_risk_factor = neighbor.prediction.ignition_risk

            score = round(
                min(
                    1.0,
                    0.35 * source_temp_factor
                    + 0.30 * source_smoke_factor
                    + 0.20 * opening_bonus
                    + 0.15 * target_risk_factor,
                ),
                3,
            )

            drivers = []

            if any_open:
                drivers.append("Open doorway between rooms")
            else:
                drivers.append("Closed doorway limiting transfer")

            if room.state.upper_temp_c > 80:
                drivers.append("High source room upper-layer temperature")

            if room.state.smoke_mass_kg > 1.0:
                drivers.append("Sustained smoke accumulation in source room")

            if neighbor.prediction.ignition_risk > 0.4:
                drivers.append("Target room already showing elevated ignition risk")

            if neighbor.prediction.incoming_smoke_flow_kg_s > 0.01:
                drivers.append("Measured incoming smoke flow into target room")

            if neighbor.prediction.incoming_heat_flux_kw_m2 > 0.5:
                drivers.append("Measured incoming heat flux into target room")

            if any_open:
                counterfactual = "Closing the connecting door would reduce spread risk."
            else:
                counterfactual = "Opening the connecting door would increase spread risk."

            if any_open and room.state.smoke_mass_kg > 1.0:
                reason = (
                    f"{neighbor.meta_name} is exposed through an open connection "
                    f"to a smoke-filled source room."
                )
            elif any_open:
                reason = (
                    f"{neighbor.meta_name} is adjacent through an open doorway "
                    f"to a heated room."
                )
            else:
                reason = (
                    f"{neighbor.meta_name} is adjacent, but the closed door "
                    f"is limiting smoke spread."
                )

            candidates.append(
                {
                    "room_id": neighbor_id,
                    "room_name": neighbor.meta_name,
                    "spread_score": score,
                    "reason": reason,
                    "drivers": drivers[:5],
                    "counterfactual": counterfactual,
                    "confidence": (
                        "High"
                        if score >= 0.7
                        else "Medium"
                        if score >= 0.4
                        else "Low"
                    ),
                }
            )

    candidates.sort(key=lambda item: item["spread_score"], reverse=True)

    deduped = []
    seen = set()
    for candidate in candidates:
        if candidate["room_id"] not in seen:
            deduped.append(candidate)
            seen.add(candidate["room_id"])

    system_state["prediction"]["next_room_candidates"] = deduped[:5]
    system_state["prediction"]["most_likely_next_room"] = (
        deduped[0]["room_id"] if deduped else None
    )
    system_state["prediction"]["estimated_spread_time_s"] = 90 if deduped else None


async def simulation_loop():
    while True:
        try:
            async with state_lock:
                if system_state["sim"]["running"]:
                    simulation_step(system_state)
                    refresh_derived_state()
                sleep_for = system_state["sim"]["dt_s"]

            await asyncio.sleep(sleep_for)

        except asyncio.CancelledError:
            logger.info("Simulation loop cancelled")
            raise

        except Exception:
            logger.exception("Simulation loop crashed during step")
            await asyncio.sleep(1.0)

@app.on_event("startup")
async def startup_event():
    global _last_hall_alarm_state

    print(f"DEBUG startup: port={MOTOR_BRIDGE_PORT} baud={MOTOR_BRIDGE_BAUD} mode={MOTOR_BRIDGE_MODE}")

    existing_task = getattr(app.state, "sim_task", None)
    if existing_task and not existing_task.done():
        logger.info("Simulation task already running")
    else:
        async with state_lock:
            refresh_derived_state()
            _last_hall_alarm_state = get_hall_alarm_active()

        app.state.sim_task = asyncio.create_task(simulation_loop())
        logger.info("Simulation task started")

    # Start serial listener thread (for logging MCU debug lines)
    def _start_listener():
        _serial_listener_loop()

    listener_thread = threading.Thread(target=_start_listener, daemon=True)
    listener_thread.start()
    app.state.serial_listener_thread = listener_thread

@app.on_event("shutdown")
async def shutdown_event():
    global _serial_connection

    sim_task = getattr(app.state, "sim_task", None)
    if sim_task is not None:
        sim_task.cancel()
        logger.info("Cancelling simulation task")
        try:
            await sim_task
        except asyncio.CancelledError:
            logger.info("Simulation task cancelled cleanly")

    # Stop any ongoing PC beep
    stop_beep()

    if _serial_connection is not None:
        try:
            _serial_connection.close()
        finally:
            _serial_connection = None
            
@app.get("/", response_class=HTMLResponse)
async def dashboard(request: Request):
    return templates.TemplateResponse(
        request=request,
        name="dashboard.html",
        context={
            "title": "Fire Alarm Digital Twin",
            "request": request,
        },
    )


@app.get("/state")
async def get_state():
    async with state_lock:
        return build_frontend_state()


@app.get("/stream")
async def stream(request: Request):
    async def event_generator():
        while True:
            if await request.is_disconnected():
                logger.info("SSE client disconnected")
                break

            async with state_lock:
                payload = json.dumps(build_frontend_state())
                sleep_for = system_state["sim"]["dt_s"]

            yield f"data: {payload}\n\n"
            await asyncio.sleep(sleep_for)

    return StreamingResponse(event_generator(), media_type="text/event-stream")


@app.post("/action")
async def perform_action(action_request: ActionRequest):
    action = action_request.action
    room_id = action_request.room_id
    opening_id = action_request.opening_id

    async with state_lock:
        if action == "ignite_room" and room_id:
            room = get_room(room_id)
            if room and not room.alarm.offline:
                configured = configure_fire_scenario(
                    room_id=room_id,
                    fire_size=action_request.fire_size,
                    growth_curve=action_request.growth_curve,
                    ignition_x=action_request.ignition_x,
                    ignition_y=action_request.ignition_y,
                )

                if configured:
                    ignite_room(system_state, room_id)
                    add_event(
                        system_state,
                        f"Fire started in {room.meta_name} ({room.fuel.scenario_size}, {room.fuel.growth_curve})",
                        event_type="fire",
                        severity="critical",
                    )
                    refresh_derived_state()

        elif action == "toggle_offline" and room_id:
            toggle_room_offline(room_id)
            refresh_derived_state()

        elif action == "pull_station":
            activate_pull_station(room_id)
            refresh_derived_state()

        elif action == "toggle_supervisory":
            toggle_supervisory()
            refresh_derived_state()

        elif action == "toggle_opening" and opening_id:
            toggle_opening(opening_id)
            refresh_derived_state()

        elif action == "silence":
            silence_panel()
            refresh_derived_state()

        elif action == "reset":
            reset_simulation_state()
            add_event(system_state, "Simulation reset", event_type="sim", severity="info")
            refresh_derived_state()

        elif action == "pause":
            system_state["sim"]["running"] = False
           
