from pydantic import BaseModel
from typing import Optional


class FuelState(BaseModel):
    primary_fuel: str
    fuel_load_density_mj_m2: float
    ignition_temp_c: float
    burning: bool = False
    burn_start_time_s: Optional[float] = None
    hrr_kw: float = 0.0
    hrr_max_kw: float = 2500.0
    growth_curve: str = "t_squared_medium"
    scenario_size: str = "medium"
    ignition_x: Optional[float] = None
    ignition_y: Optional[float] = None


class LayerState(BaseModel):
    upper_temp_c: float = 21.0
    lower_temp_c: float = 21.0
    upper_layer_mass_kg: float = 0.0
    lower_layer_mass_kg: float = 0.0
    upper_layer_volume_m3: float = 0.0
    lower_layer_volume_m3: float = 0.0
    smoke_mass_kg: float = 0.0
    smoke_optical_density: float = 0.0
    interface_height_m: float = 2.5
    oxygen_volume_fraction: float = 0.209
    co_ppm: float = 0.0
    visibility_m: float = 30.0
    pressure_pa: float = 101325.0


class AlarmState(BaseModel):
    detector_id: str
    detector_type: str = "smoke"
    detector_status: str = "Normal"
    heat_detector_status: str = "Normal"
    manual_pull_station: bool = False
    offline: bool = False
    trouble: bool = False


class PredictionState(BaseModel):
    ignition_risk: float = 0.0
    untenability_risk: float = 0.0
    predicted_time_to_alarm_s: Optional[float] = None
    predicted_time_to_flashover_s: Optional[float] = None
    incoming_heat_flux_kw_m2: float = 0.0
    incoming_smoke_flow_kg_s: float = 0.0


class RoomSimulation(BaseModel):
    room_id: str
    meta_name: str
    floor: str
    room_type: str
    area_m2: float
    volume_m3: float
    fuel: FuelState
    state: LayerState
    alarm: AlarmState
    prediction: PredictionState