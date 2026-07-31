import math


CP_AIR_KJ_PER_KG_K = 1.0
AIR_DENSITY_KG_PER_M3 = 1.2
AMBIENT_OXYGEN_FRACTION = 0.209
AMBIENT_PRESSURE_PA = 101325.0
SMOKE_YIELD_KG_PER_KJ = 0.00004
CONVECTIVE_FRACTION = 0.65

T_SQUARED_ALPHA = {
    "t_squared_slow": 0.00293,
    "t_squared_medium": 0.01172,
    "t_squared_fast": 0.0469,
    "t_squared_ultrafast": 0.1876
}


def ignite_room(system_state, room_id: str):
    room = system_state["rooms"].get(room_id)
    if not room or room.alarm.offline:
        return

    room.fuel.burning = True
    if room.fuel.burn_start_time_s is None:
        room.fuel.burn_start_time_s = system_state["sim"]["time_s"]


def get_room_height_m(room):
    return max(2.2, room.volume_m3 / max(0.5, room.area_m2))


def get_fire_time_s(system_state, room):
    if room.fuel.burn_start_time_s is None:
        return 0.0
    return max(0.0, system_state["sim"]["time_s"] - room.fuel.burn_start_time_s)


def get_growth_alpha(room):
    return T_SQUARED_ALPHA.get(room.fuel.growth_curve, T_SQUARED_ALPHA["t_squared_medium"])


def update_layer_geometry(room):
    room_height_m = get_room_height_m(room)
    interface_height_m = max(0.15, min(room_height_m, room.state.interface_height_m))

    lower_volume = room.area_m2 * interface_height_m
    upper_volume = max(0.05, room.volume_m3 - lower_volume)

    room.state.interface_height_m = interface_height_m
    room.state.lower_layer_volume_m3 = max(0.05, lower_volume)
    room.state.upper_layer_volume_m3 = max(0.05, upper_volume)

    room.state.lower_layer_mass_kg = max(0.05, room.state.lower_layer_volume_m3 * AIR_DENSITY_KG_PER_M3)
    room.state.upper_layer_mass_kg = max(
        0.05,
        room.state.upper_layer_volume_m3 * AIR_DENSITY_KG_PER_M3 + room.state.smoke_mass_kg
    )


def compute_target_hrr_kw(room, fire_time_s):
    if not room.fuel.burning:
        return 0.0

    alpha = get_growth_alpha(room)
    target_hrr = alpha * fire_time_s * fire_time_s
    oxygen_limit = max(0.25, min(1.0, room.state.oxygen_volume_fraction / AMBIENT_OXYGEN_FRACTION))

    return min(room.fuel.hrr_max_kw, target_hrr * oxygen_limit)


def update_fire_hrr(room, dt_s, target_hrr_kw):
    response = min(1.0, 0.35 * dt_s)
    room.fuel.hrr_kw += (target_hrr_kw - room.fuel.hrr_kw) * response
    room.fuel.hrr_kw = max(0.0, min(room.fuel.hrr_kw, room.fuel.hrr_max_kw))


def plume_entrainment_kg_per_s(room):
    if room.fuel.hrr_kw <= 1.0:
        return 0.0

    interface_height = max(0.2, room.state.interface_height_m)
    return max(0.0, 0.071 * (room.fuel.hrr_kw ** (1.0 / 3.0)) * (interface_height ** (5.0 / 3.0)))


def update_fire_room(system_state, room):
    dt_s = system_state["sim"]["dt_s"]
    ambient_temp_c = system_state["sim"]["ambient_temp_c"]

    update_layer_geometry(room)

    if not room.fuel.burning:
        room.fuel.hrr_kw = max(0.0, room.fuel.hrr_kw - 6.0 * dt_s)
        return

    fire_time_s = get_fire_time_s(system_state, room)
    target_hrr_kw = compute_target_hrr_kw(room, fire_time_s)
    update_fire_hrr(room, dt_s, target_hrr_kw)

    released_energy_kj = room.fuel.hrr_kw * dt_s
    convective_energy_kj = released_energy_kj * CONVECTIVE_FRACTION
    entrained_mass_kg = plume_entrainment_kg_per_s(room) * dt_s
    smoke_generated_kg = released_energy_kj * SMOKE_YIELD_KG_PER_KJ

    upper_mass = max(1.0, room.state.upper_layer_mass_kg)
    delta_upper_temp = convective_energy_kj / max(1.0, upper_mass * CP_AIR_KJ_PER_KG_K)
    room.state.upper_temp_c = min(800.0, room.state.upper_temp_c + delta_upper_temp)

    mixing_fraction = 0.015 * dt_s
    room.state.lower_temp_c += (room.state.upper_temp_c - room.state.lower_temp_c) * mixing_fraction
    room.state.lower_temp_c = min(room.state.upper_temp_c, max(ambient_temp_c, room.state.lower_temp_c))

    room.state.smoke_mass_kg += smoke_generated_kg + 0.10 * entrained_mass_kg

    layer_growth_volume = (entrained_mass_kg / AIR_DENSITY_KG_PER_M3) * 0.45
    interface_drop = layer_growth_volume / max(0.5, room.area_m2)
    room.state.interface_height_m = max(0.15, room.state.interface_height_m - interface_drop)

    oxygen_drop = 0.000015 * room.fuel.hrr_kw * dt_s / max(1.0, room.volume_m3)
    room.state.oxygen_volume_fraction = max(0.10, room.state.oxygen_volume_fraction - oxygen_drop)

    co_rise = 2.5 * room.fuel.hrr_kw * dt_s / max(1.0, room.volume_m3)
    room.state.co_ppm = min(20000.0, room.state.co_ppm + co_rise)

    room.state.pressure_pa = AMBIENT_PRESSURE_PA + max(0.0, room.state.upper_temp_c - ambient_temp_c) * 0.8

    update_smoke_optics(room)
    update_layer_geometry(room)


def update_smoke_optics(room):
    smoke_concentration = room.state.smoke_mass_kg / max(0.1, room.volume_m3)
    extinction_coeff = 8.0 * smoke_concentration
    room.state.smoke_optical_density = extinction_coeff

    room.state.visibility_m = max(0.3, min(30.0, 3.0 / max(0.1, extinction_coeff)))


def opening_flow_factor(opening):
    area = opening.width_m * opening.height_m
    if opening.is_open:
        return area
    return area * 0.08


def transfer_between_rooms(system_state):
    dt_s = system_state["sim"]["dt_s"]

    smoke_delta = {room_id: 0.0 for room_id in system_state["rooms"]}
    upper_temp_delta = {room_id: 0.0 for room_id in system_state["rooms"]}
    lower_temp_delta = {room_id: 0.0 for room_id in system_state["rooms"]}
    oxygen_delta = {room_id: 0.0 for room_id in system_state["rooms"]}
    co_delta = {room_id: 0.0 for room_id in system_state["rooms"]}
    incoming_smoke_flow = {room_id: 0.0 for room_id in system_state["rooms"]}
    incoming_heat_flux = {room_id: 0.0 for room_id in system_state["rooms"]}

    for opening in system_state["openings"].values():
        room_a = system_state["rooms"][opening.from_room]
        room_b = system_state["rooms"][opening.to_room]

        flow_area = opening_flow_factor(opening)
        exchange_coeff = 0.010 * flow_area * dt_s

        temp_diff = room_a.state.upper_temp_c - room_b.state.upper_temp_c
        smoke_diff = room_a.state.smoke_mass_kg - room_b.state.smoke_mass_kg
        oxygen_diff = room_a.state.oxygen_volume_fraction - room_b.state.oxygen_volume_fraction
        co_diff = room_a.state.co_ppm - room_b.state.co_ppm

        if temp_diff > 0 or smoke_diff > 0:
            moved_smoke = max(0.0, smoke_diff) * exchange_coeff
            moved_heat = max(0.0, temp_diff) * exchange_coeff
            moved_oxygen = max(0.0, oxygen_diff) * exchange_coeff
            moved_co = max(0.0, co_diff) * exchange_coeff

            smoke_delta[room_b.room_id] += moved_smoke
            upper_temp_delta[room_b.room_id] += moved_heat * 0.24
            lower_temp_delta[room_b.room_id] += moved_heat * 0.07
            oxygen_delta[room_b.room_id] += moved_oxygen * 0.4
            co_delta[room_b.room_id] += moved_co * 0.4

            smoke_delta[room_a.room_id] -= moved_smoke * 0.75
            co_delta[room_a.room_id] -= moved_co * 0.5

            incoming_smoke_flow[room_b.room_id] += moved_smoke / max(dt_s, 0.1)
            incoming_heat_flux[room_b.room_id] += moved_heat / max(0.5, room_b.area_m2)

        if temp_diff < 0 or smoke_diff < 0:
            moved_smoke = max(0.0, -smoke_diff) * exchange_coeff
            moved_heat = max(0.0, -temp_diff) * exchange_coeff
            moved_oxygen = max(0.0, -oxygen_diff) * exchange_coeff
            moved_co = max(0.0, -co_diff) * exchange_coeff

            smoke_delta[room_a.room_id] += moved_smoke
            upper_temp_delta[room_a.room_id] += moved_heat * 0.24
            lower_temp_delta[room_a.room_id] += moved_heat * 0.07
            oxygen_delta[room_a.room_id] += moved_oxygen * 0.4
            co_delta[room_a.room_id] += moved_co * 0.4

            smoke_delta[room_b.room_id] -= moved_smoke * 0.75
            co_delta[room_b.room_id] -= moved_co * 0.5

            incoming_smoke_flow[room_a.room_id] += moved_smoke / max(dt_s, 0.1)
            incoming_heat_flux[room_a.room_id] += moved_heat / max(0.5, room_a.area_m2)

    for room_id, room in system_state["rooms"].items():
        room.state.smoke_mass_kg = max(0.0, room.state.smoke_mass_kg + smoke_delta[room_id])
        room.state.upper_temp_c = min(800.0, room.state.upper_temp_c + upper_temp_delta[room_id])
        room.state.lower_temp_c = min(room.state.upper_temp_c, room.state.lower_temp_c + lower_temp_delta[room_id])
        room.state.oxygen_volume_fraction = max(
            0.10,
            min(AMBIENT_OXYGEN_FRACTION, room.state.oxygen_volume_fraction + oxygen_delta[room_id])
        )
        room.state.co_ppm = max(0.0, min(20000.0, room.state.co_ppm + co_delta[room_id]))

        if smoke_delta[room_id] > 0.01:
            room.state.interface_height_m = max(0.15, room.state.interface_height_m - smoke_delta[room_id] * 0.02)

        room.prediction.incoming_smoke_flow_kg_s = round(incoming_smoke_flow[room_id], 4)
        room.prediction.incoming_heat_flux_kw_m2 = round(incoming_heat_flux[room_id], 4)

        update_smoke_optics(room)
        update_layer_geometry(room)


def cool_and_recover_room(system_state, room):
    dt_s = system_state["sim"]["dt_s"]
    ambient_temp_c = system_state["sim"]["ambient_temp_c"]
    room_height = get_room_height_m(room)

    if not room.fuel.burning:
        room.state.upper_temp_c = max(ambient_temp_c, room.state.upper_temp_c - 0.45 * dt_s)
        room.state.lower_temp_c = max(ambient_temp_c, room.state.lower_temp_c - 0.20 * dt_s)
        room.state.smoke_mass_kg = max(0.0, room.state.smoke_mass_kg - 0.0008 * room.volume_m3 * dt_s)
        room.state.interface_height_m = min(room_height, room.state.interface_height_m + 0.012 * dt_s)
        room.state.co_ppm = max(0.0, room.state.co_ppm - 1.5 * dt_s)

    room.state.oxygen_volume_fraction = min(
        AMBIENT_OXYGEN_FRACTION,
        room.state.oxygen_volume_fraction + 0.00001 * dt_s
    )

    room.state.pressure_pa += (AMBIENT_PRESSURE_PA - room.state.pressure_pa) * min(1.0, 0.08 * dt_s)

    update_smoke_optics(room)
    update_layer_geometry(room)


def update_detector_state(room):
    if room.alarm.offline:
        room.alarm.detector_status = "Offline"
        room.alarm.heat_detector_status = "Offline"
        return

    if room.alarm.manual_pull_station:
        room.alarm.detector_status = "Alarm"
        room.alarm.heat_detector_status = "Alarm"
        return

    room.alarm.detector_status = "Alarm" if (
        room.state.smoke_optical_density >= 0.08 or
        room.state.visibility_m <= 10.0 or
        room.state.smoke_mass_kg >= 0.25
    ) else "Normal"

    room.alarm.heat_detector_status = "Alarm" if (
        room.state.upper_temp_c >= 57.0 or
        room.state.lower_temp_c >= 50.0
    ) else "Normal"


def update_prediction_state(room):
    temp_factor = min(1.0, max(0.0, room.state.upper_temp_c - 25.0) / 300.0)
    smoke_factor = min(1.0, room.state.smoke_mass_kg / max(0.2, room.volume_m3 * 0.08))
    optical_factor = min(1.0, room.state.smoke_optical_density / 0.20)
    vis_factor = min(1.0, max(0.0, 10.0 - room.state.visibility_m) / 10.0)
    oxygen_factor = min(1.0, max(0.0, AMBIENT_OXYGEN_FRACTION - room.state.oxygen_volume_fraction) / 0.08)
    co_factor = min(1.0, room.state.co_ppm / 2500.0)
    layer_factor = min(1.0, max(0.0, get_room_height_m(room) - room.state.interface_height_m) / get_room_height_m(room))

    room.prediction.ignition_risk = round(
        min(1.0, 0.28 * temp_factor + 0.22 * smoke_factor + 0.14 * optical_factor + 0.12 * vis_factor + 0.12 * layer_factor + 0.12 * room.prediction.incoming_heat_flux_kw_m2 / 10.0),
        3
    )

    room.prediction.untenability_risk = round(
        min(1.0, 0.18 * temp_factor + 0.16 * smoke_factor + 0.16 * optical_factor + 0.16 * vis_factor + 0.14 * oxygen_factor + 0.12 * co_factor + 0.08 * layer_factor),
        3
    )

    if room.alarm.detector_status == "Alarm" or room.alarm.heat_detector_status == "Alarm":
        room.prediction.predicted_time_to_alarm_s = 0.0
    elif room.prediction.ignition_risk >= 0.6:
        room.prediction.predicted_time_to_alarm_s = 30.0
    elif room.prediction.ignition_risk >= 0.3:
        room.prediction.predicted_time_to_alarm_s = 90.0
    else:
        room.prediction.predicted_time_to_alarm_s = None

    if room.state.upper_temp_c >= 500.0 and room.state.interface_height_m <= 0.6:
        room.prediction.predicted_time_to_flashover_s = 0.0
    elif room.state.upper_temp_c >= 350.0 and room.state.interface_height_m <= 1.0:
        room.prediction.predicted_time_to_flashover_s = 60.0
    else:
        room.prediction.predicted_time_to_flashover_s = None


def maybe_trigger_secondary_ignition(system_state):
    for room in system_state["rooms"].values():
        if room.fuel.burning or room.alarm.offline:
            continue

        ignition_temp_factor = min(1.0, max(0.0, room.state.upper_temp_c - room.fuel.ignition_temp_c) / 150.0)
        smoke_factor = min(1.0, room.prediction.incoming_smoke_flow_kg_s / 0.15)
        heat_flux_factor = min(1.0, room.prediction.incoming_heat_flux_kw_m2 / 12.0)

        score = 0.50 * ignition_temp_factor + 0.20 * smoke_factor + 0.30 * heat_flux_factor

        if score >= 0.92:
            room.fuel.burning = True
            if room.fuel.burn_start_time_s is None:
                room.fuel.burn_start_time_s = system_state["sim"]["time_s"]


def simulation_step(system_state):
    dt_s = system_state["sim"]["dt_s"]
    system_state["sim"]["time_s"] += dt_s

    for room in system_state["rooms"].values():
        room.prediction.incoming_smoke_flow_kg_s = 0.0
        room.prediction.incoming_heat_flux_kw_m2 = 0.0

    for room in system_state["rooms"].values():
        update_fire_room(system_state, room)

    transfer_between_rooms(system_state)

    for room in system_state["rooms"].values():
        cool_and_recover_room(system_state, room)
        update_detector_state(room)
        update_prediction_state(room)

    maybe_trigger_secondary_ignition(system_state)