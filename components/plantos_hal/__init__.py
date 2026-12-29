"""
PlantOS Hardware Abstraction Layer (HAL) Component

ESPHome Python integration for the HAL component.
Provides platform-agnostic hardware interface for the unified Controller.
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import light, sensor, binary_sensor, output, switch, time, number
from esphome.const import (
    CONF_ID,
)

# Import FloatOutput for PWM pump control
FloatOutput = output.FloatOutput

# Define namespace and classes
plantos_hal_ns = cg.esphome_ns.namespace('plantos_hal')
HAL = plantos_hal_ns.class_('HAL')
ESPHomeHAL = plantos_hal_ns.class_('ESPHomeHAL', HAL, cg.Component)

# ActuatorSafetyGate namespace and class reference
actuator_safety_gate_ns = cg.esphome_ns.namespace('actuator_safety_gate')
ActuatorSafetyGate = actuator_safety_gate_ns.class_('ActuatorSafetyGate', cg.Component)

# Configuration keys
CONF_SYSTEM_LED = 'system_led'
CONF_PH_SENSOR = 'ph_sensor'
CONF_PH_SENSOR_COMPONENT = 'ph_sensor_component'
CONF_TEMPERATURE_SENSOR = 'temperature_sensor'
CONF_AIR_TEMPERATURE_SENSOR = 'air_temperature_sensor'
CONF_AIR_HUMIDITY_SENSOR = 'air_humidity_sensor'
CONF_AIR_PRESSURE_SENSOR = 'air_pressure_sensor'
CONF_EC_SENSOR = 'ec_sensor'
CONF_TDS_SENSOR_COMPONENT = 'tds_sensor_component'
CONF_WATER_LEVEL_HIGH_SENSOR = 'water_level_high_sensor'
CONF_WATER_LEVEL_LOW_SENSOR = 'water_level_low_sensor'
CONF_WATER_LEVEL_EMPTY_SENSOR = 'water_level_empty_sensor'
CONF_TIME_SOURCE = 'time_source'
CONF_PH_READING_INTERVAL = 'ph_reading_interval'
CONF_PH_MIN = 'ph_min'
CONF_PH_MAX = 'ph_max'

# Actuator GPIO output keys (Phase 2 - 6 actuators)
# NOTE: Using outputs instead of switches to avoid circular dependency
CONF_MAG_VALVE_OUTPUT = 'mag_valve_output'
CONF_PUMP_PH_OUTPUT = 'pump_ph_output'
CONF_PUMP_GROW_OUTPUT = 'pump_grow_output'
CONF_PUMP_MICRO_OUTPUT = 'pump_micro_output'
CONF_PUMP_BLOOM_OUTPUT = 'pump_bloom_output'
CONF_PUMP_WASTEWATER_OUTPUT = 'pump_wastewater_output'

# Shelly HTTP switch keys (MVP: AirPump, WastewaterPump, GrowLight)
CONF_AIR_PUMP_SWITCH = 'air_pump_switch'
CONF_WASTEWATER_PUMP_SWITCH = 'wastewater_pump_switch'
CONF_GROW_LIGHT_SWITCH = 'grow_light_switch'

# ActuatorSafetyGate reference (for state sync on Shelly poll)
CONF_ACTUATOR_SAFETY_GATE = 'actuator_safety_gate'

# Address of the camera node (docs/camera-protocol.md). Missing = no camera
CONF_CAMERA_HOST = 'camera_host'

# Valve configuration. The tank volumes are per preset: `plantos_controller: presets:`
# (the controller pushes the active preset's volumes into the HAL at boot and on every change).
CONF_MAG_VALVE_FLOW_RATE = 'mag_valve_flow_rate_ml_s'

# Pump configuration keys (flow rate and PWM intensity for calibration)
CONF_PUMP_PH_FLOW_RATE = 'pump_ph_flow_rate_ml_s'
CONF_PUMP_PH_PWM = 'pump_ph_pwm_intensity'
CONF_PUMP_GROW_FLOW_RATE = 'pump_grow_flow_rate_ml_s'
CONF_PUMP_GROW_PWM = 'pump_grow_pwm_intensity'
CONF_PUMP_MICRO_FLOW_RATE = 'pump_micro_flow_rate_ml_s'
CONF_PUMP_MICRO_PWM = 'pump_micro_pwm_intensity'
CONF_PUMP_BLOOM_FLOW_RATE = 'pump_bloom_flow_rate_ml_s'
CONF_PUMP_BLOOM_PWM = 'pump_bloom_pwm_intensity'

# Optional number entities (0-100 %) that set the pump PWM at runtime and after a reboot
PWM_NUMBER_KEYS = {
    'pump_ph_pwm_number': 'AcidPump',
    'pump_grow_pwm_number': 'NutrientPumpA',
    'pump_micro_pwm_number': 'NutrientPumpB',
    'pump_bloom_pwm_number': 'NutrientPumpC',
}

# Configuration schema
CONFIG_SCHEMA = cv.Schema({
    cv.GenerateID(): cv.declare_id(ESPHomeHAL),
    cv.Required(CONF_SYSTEM_LED): cv.use_id(light.LightState),
    cv.Required(CONF_PH_SENSOR): cv.use_id(sensor.Sensor),
    cv.Required(CONF_PH_SENSOR_COMPONENT): cv.use_id(cg.PollingComponent),  # EZO pH UART component
    cv.Optional(CONF_TEMPERATURE_SENSOR): cv.use_id(sensor.Sensor),
    cv.Optional(CONF_AIR_TEMPERATURE_SENSOR): cv.use_id(sensor.Sensor),
    cv.Optional(CONF_AIR_HUMIDITY_SENSOR): cv.use_id(sensor.Sensor),
    cv.Optional(CONF_AIR_PRESSURE_SENSOR): cv.use_id(sensor.Sensor),
    cv.Optional(CONF_EC_SENSOR): cv.use_id(sensor.Sensor),
    cv.Optional(CONF_TDS_SENSOR_COMPONENT): cv.use_id(sensor.Sensor),
    cv.Optional(CONF_WATER_LEVEL_HIGH_SENSOR): cv.use_id(binary_sensor.BinarySensor),
    cv.Optional(CONF_WATER_LEVEL_LOW_SENSOR): cv.use_id(binary_sensor.BinarySensor),
    cv.Optional(CONF_WATER_LEVEL_EMPTY_SENSOR): cv.use_id(binary_sensor.BinarySensor),
    cv.Optional(CONF_TIME_SOURCE): cv.use_id(time.RealTimeClock),
    cv.Optional(CONF_PH_READING_INTERVAL, default='2h'): cv.positive_time_period_milliseconds,
    cv.Optional(CONF_PH_MIN, default=5.5): cv.float_range(min=0.0, max=14.0),
    cv.Optional(CONF_PH_MAX, default=6.5): cv.float_range(min=0.0, max=14.0),

    # Actuator GPIO outputs (Phase 2: Hardware Control - 6 actuators)
    # NOTE: Using FloatOutput (LEDC PWM) for variable pump intensity control
    cv.Optional(CONF_MAG_VALVE_OUTPUT): cv.use_id(output.FloatOutput),
    cv.Optional(CONF_PUMP_PH_OUTPUT): cv.use_id(output.FloatOutput),
    cv.Optional(CONF_PUMP_GROW_OUTPUT): cv.use_id(output.FloatOutput),
    cv.Optional(CONF_PUMP_MICRO_OUTPUT): cv.use_id(output.FloatOutput),
    cv.Optional(CONF_PUMP_BLOOM_OUTPUT): cv.use_id(output.FloatOutput),
    cv.Optional(CONF_PUMP_WASTEWATER_OUTPUT): cv.use_id(output.FloatOutput),

    # Shelly HTTP switches (MVP: AirPump, WastewaterPump, GrowLight)
    cv.Optional(CONF_AIR_PUMP_SWITCH): cv.use_id(switch.Switch),
    cv.Optional(CONF_WASTEWATER_PUMP_SWITCH): cv.use_id(switch.Switch),
    cv.Optional(CONF_GROW_LIGHT_SWITCH): cv.use_id(switch.Switch),

    # ActuatorSafetyGate reference (for state sync on Shelly poll)
    cv.Optional(CONF_ACTUATOR_SAFETY_GATE): cv.use_id(ActuatorSafetyGate),

    cv.Optional(CONF_CAMERA_HOST): cv.All(cv.string_strict, cv.Length(min=1, max=63)),

    # Valve configuration (tank volumes: plantos_controller presets)
    cv.Optional(CONF_MAG_VALVE_FLOW_RATE, default=50.0): cv.float_range(min=0.001, max=1000.0),

    # Pump calibration configuration (flow rates and PWM intensities)
    cv.Optional(CONF_PUMP_PH_FLOW_RATE, default=1.0): cv.float_range(min=0.001, max=100.0),
    cv.Optional(CONF_PUMP_PH_PWM, default=1.0): cv.percentage,
    cv.Optional(CONF_PUMP_GROW_FLOW_RATE, default=1.0): cv.float_range(min=0.001, max=100.0),
    cv.Optional(CONF_PUMP_GROW_PWM, default=1.0): cv.percentage,
    cv.Optional(CONF_PUMP_MICRO_FLOW_RATE, default=1.0): cv.float_range(min=0.001, max=100.0),
    cv.Optional(CONF_PUMP_MICRO_PWM, default=1.0): cv.percentage,
    cv.Optional(CONF_PUMP_BLOOM_FLOW_RATE, default=1.0): cv.float_range(min=0.001, max=100.0),
    cv.Optional(CONF_PUMP_BLOOM_PWM, default=1.0): cv.percentage,
    **{cv.Optional(key): cv.use_id(number.Number) for key in PWM_NUMBER_KEYS},
}).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    """
    Code generation for PlantOS HAL component.

    Injects hardware dependencies (LED, sensors) into the HAL instance.
    """
    # Create HAL instance
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    # Inject LED dependency
    led = await cg.get_variable(config[CONF_SYSTEM_LED])
    cg.add(var.set_led(led))

    # Inject pH sensor dependency
    ph = await cg.get_variable(config[CONF_PH_SENSOR])
    cg.add(var.set_ph_sensor(ph))

    # Inject pH sensor component dependency (for calibration and direct readings)
    ph_component = await cg.get_variable(config[CONF_PH_SENSOR_COMPONENT])
    cg.add(var.set_ph_sensor_component(ph_component))

    # Inject temperature sensor dependency (optional)
    if CONF_TEMPERATURE_SENSOR in config:
        temperature_sensor = await cg.get_variable(config[CONF_TEMPERATURE_SENSOR])
        cg.add(var.set_temperature_sensor(temperature_sensor))

    # BME280 air sensors (optional, status report only)
    air = []
    for key in (CONF_AIR_TEMPERATURE_SENSOR, CONF_AIR_HUMIDITY_SENSOR, CONF_AIR_PRESSURE_SENSOR):
        air.append(await cg.get_variable(config[key]) if key in config else cg.nullptr)
    if any(key in config for key in (CONF_AIR_TEMPERATURE_SENSOR, CONF_AIR_HUMIDITY_SENSOR, CONF_AIR_PRESSURE_SENSOR)):
        cg.add(var.set_air_sensors(*air))

    # Inject EC sensor dependency (optional)
    if CONF_EC_SENSOR in config:
        ec_sensor = await cg.get_variable(config[CONF_EC_SENSOR])
        cg.add(var.set_ec_sensor(ec_sensor))

    # Inject TDS sensor component for EC calibration (optional)
    if CONF_TDS_SENSOR_COMPONENT in config:
        tds = await cg.get_variable(config[CONF_TDS_SENSOR_COMPONENT])
        cg.add(var.set_tds_sensor_component(tds))

    # Inject water level sensor dependencies (optional)
    if CONF_WATER_LEVEL_HIGH_SENSOR in config:
        water_level_high = await cg.get_variable(config[CONF_WATER_LEVEL_HIGH_SENSOR])
        cg.add(var.set_water_level_high_sensor(water_level_high))

    if CONF_WATER_LEVEL_LOW_SENSOR in config:
        water_level_low = await cg.get_variable(config[CONF_WATER_LEVEL_LOW_SENSOR])
        cg.add(var.set_water_level_low_sensor(water_level_low))

    if CONF_WATER_LEVEL_EMPTY_SENSOR in config:
        water_level_empty = await cg.get_variable(config[CONF_WATER_LEVEL_EMPTY_SENSOR])
        cg.add(var.set_water_level_empty_sensor(water_level_empty))

    # Inject time source dependency (optional)
    if CONF_TIME_SOURCE in config:
        time_source = await cg.get_variable(config[CONF_TIME_SOURCE])
        cg.add(var.set_time_source(time_source))

    # Set pH reading interval configuration
    cg.add(var.set_ph_reading_interval(config[CONF_PH_READING_INTERVAL]))

    # Set pH range configuration
    cg.add(var.set_ph_range(config[CONF_PH_MIN], config[CONF_PH_MAX]))

    # Inject actuator GPIO outputs (Phase 2: Hardware Control)
    if CONF_MAG_VALVE_OUTPUT in config:
        mag_valve_out = await cg.get_variable(config[CONF_MAG_VALVE_OUTPUT])
        cg.add(var.set_mag_valve_output(mag_valve_out))

    if CONF_PUMP_PH_OUTPUT in config:
        pump_ph_out = await cg.get_variable(config[CONF_PUMP_PH_OUTPUT])
        cg.add(var.set_pump_ph_output(pump_ph_out))

    if CONF_PUMP_GROW_OUTPUT in config:
        pump_grow_out = await cg.get_variable(config[CONF_PUMP_GROW_OUTPUT])
        cg.add(var.set_pump_grow_output(pump_grow_out))

    if CONF_PUMP_MICRO_OUTPUT in config:
        pump_micro_out = await cg.get_variable(config[CONF_PUMP_MICRO_OUTPUT])
        cg.add(var.set_pump_micro_output(pump_micro_out))

    if CONF_PUMP_BLOOM_OUTPUT in config:
        pump_bloom_out = await cg.get_variable(config[CONF_PUMP_BLOOM_OUTPUT])
        cg.add(var.set_pump_bloom_output(pump_bloom_out))

    if CONF_PUMP_WASTEWATER_OUTPUT in config:
        pump_wastewater_out = await cg.get_variable(config[CONF_PUMP_WASTEWATER_OUTPUT])
        cg.add(var.set_pump_wastewater_output(pump_wastewater_out))

    # Inject Shelly HTTP switches (MVP: AirPump, WastewaterPump, GrowLight)
    if CONF_AIR_PUMP_SWITCH in config:
        air_pump_sw = await cg.get_variable(config[CONF_AIR_PUMP_SWITCH])
        cg.add(var.set_air_pump_switch(air_pump_sw))

    if CONF_WASTEWATER_PUMP_SWITCH in config:
        wastewater_pump_sw = await cg.get_variable(config[CONF_WASTEWATER_PUMP_SWITCH])
        cg.add(var.set_wastewater_pump_switch(wastewater_pump_sw))

    if CONF_GROW_LIGHT_SWITCH in config:
        grow_light_sw = await cg.get_variable(config[CONF_GROW_LIGHT_SWITCH])
        cg.add(var.set_grow_light_switch(grow_light_sw))

    # Inject ActuatorSafetyGate for state sync on Shelly poll
    if CONF_ACTUATOR_SAFETY_GATE in config:
        asg = await cg.get_variable(config[CONF_ACTUATOR_SAFETY_GATE])
        cg.add(var.set_actuator_safety_gate(asg))


    if CONF_CAMERA_HOST in config:
        cg.add(var.set_camera_host(config[CONF_CAMERA_HOST]))

    # Inject valve configuration
    cg.add(var.setMagValveFlowRate(config[CONF_MAG_VALVE_FLOW_RATE]))

    # Inject pump configurations (flow rates and PWM intensities)
    cg.add(var.setPumpConfig("AcidPump", config[CONF_PUMP_PH_FLOW_RATE], config[CONF_PUMP_PH_PWM]))
    cg.add(var.setPumpConfig("NutrientPumpA", config[CONF_PUMP_GROW_FLOW_RATE], config[CONF_PUMP_GROW_PWM]))
    cg.add(var.setPumpConfig("NutrientPumpB", config[CONF_PUMP_MICRO_FLOW_RATE], config[CONF_PUMP_MICRO_PWM]))
    cg.add(var.setPumpConfig("NutrientPumpC", config[CONF_PUMP_BLOOM_FLOW_RATE], config[CONF_PUMP_BLOOM_PWM]))

    # PWM sliders: their (restored) state overrides the *_pwm_intensity values above
    for key, pump in PWM_NUMBER_KEYS.items():
        if key in config:
            num = await cg.get_variable(config[key])
            cg.add(var.bindPumpPwmNumber(pump, num))

    # NOTE: pump_air_output removed - future Zigbee implementation
