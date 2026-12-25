#include "vehicle_nissan_leaf.h"

#include <Arduino.h>
#include "can/can_bus.h"
#include "metric/metric_manager.h"
#include "../lightshow/lightshow_types.h"

#define WH_PER_GID 80
#define KM_PER_KWH 6.2f
#define RESERVED_CAPACITY_KWH 0.8f // no idea where this value came from...
#define NOMINAL_PACK_VOLTAGE 360

#define PRECON_AUTO_OFF_MS 30*60*1000
#define PRECON_WIPERS_DEFER_MS 5*60*1000
#define PRECON_WIPERS_INTERVAL_MS 2*60*1000
#define PRECON_KEYFOB_COMBO_TIMEOUT 1000

#define LIGHTSHOW_DIAG_KEEPALIVE_MS 1000
#define LIGHTSHOW_DIAG_RETRY_MS 250
#define LIGHTSHOW_WIPER_INTERVAL_MS 1000

#define ID_VCM_REQ 0x797
#define ID_VCM_RES 0x79A

#define ID_LBC_REQ 0x79B
#define ID_LBC_RES 0x7BB

#define ID_BCM_REQ 0x745
#define ID_BCM_RES 0x765

#define ID_TCU 0x56E

enum ModelVariant {
  MODEL_ZE0,    // 2011-2012
  MODEL_AZE0_0, // 2013-2014
  MODEL_AZE0_1, // 2015-2016
  MODEL_AZE0_2, // 2016-2017
  MODEL_ZE1,    // 2018-2024
};

VehicleNissanLeaf::VehicleNissanLeaf() : Vehicle("nl") {}

void VehicleNissanLeaf::begin()
{
  Vehicle::begin();

  registerBus(mainBus = new CanBus(CAN_CS_PIN, CAN_INT_PIN, CAN_500KBPS));

  registerMetrics({
    /* Parameters */
    modelVariant = new IntMetric<1>(domain, "model_variant", MetricType::Parameter),
    wiperTempMin = new IntMetric<1>(domain, "wiper_temp_min", MetricType::Parameter, Unit::Celsius),
    wiperTempMax = new IntMetric<1>(domain, "wiper_temp_max", MetricType::Parameter, Unit::Celsius),
    
    /* Driving */
    speed = new FloatMetric<1>(domain, "speed", MetricType::Statistic, Unit::KilometersPerHour),
    gear = new IntMetric<1>(domain, "gear", MetricType::Statistic),
    steeringAngle = new FloatMetric<1>(domain, "steering_angle", MetricType::Statistic, Unit::None, Precision::High),
    odometer = new IntMetric<1>(domain, "odometer", MetricType::Statistic, Unit::Kilometers),
    tripDistance = new IntMetric<1>(domain, "trip_distance", MetricType::Statistic, Unit::Kilometers),
    tripEfficiency = new IntMetric<1>(domain, "trip_efficiency", MetricType::Statistic, Unit::Kilometers),
    cruiseStatus = new IntMetric<1>(domain, "cruise_status", MetricType::Statistic),
    cruiseSpeed = new IntMetric<1>(domain, "cruise_speed", MetricType::Statistic, Unit::KilometersPerHour),

    /* Battery */
    soc = new FloatMetric<1>(domain, "soc", MetricType::Statistic, Unit::Percent),
    soh = new FloatMetric<1>(domain, "soh", MetricType::Statistic, Unit::Percent),
    range = new IntMetric<1>(domain, "range", MetricType::Statistic, Unit::Kilometers),
    batteryVoltage = new FloatMetric<1>(domain, "hvb_voltage", MetricType::Statistic, Unit::Volts, Precision::Low),
    batteryCapacity = new FloatMetric<1>(domain, "hvb_capacity", MetricType::Statistic, Unit::KilowattHours),
    batteryTemp = new FloatMetric<1>(domain, "hvb_temp", MetricType::Statistic, Unit::Celsius, Precision::Low),

    /* Power */
    netPower = new FloatMetric<1>(domain, "net_power", MetricType::Statistic, Unit::Kilowatts),
    motorPower = new FloatMetric<1>(domain, "motor_power", MetricType::Statistic, Unit::Kilowatts),
    hvacPower = new FloatMetric<1>(domain, "cc_power", MetricType::Statistic, Unit::Kilowatts),
    auxPower = new FloatMetric<1>(domain, "aux_power", MetricType::Statistic, Unit::Kilowatts),
    chargePower = new FloatMetric<1>(domain, "chg_power", MetricType::Statistic, Unit::Kilowatts),

    /* Climate Control */
    hvacStatus = new IntMetric<1>(domain, "cc_status", MetricType::Statistic),
    hvacFanSpeed = new IntMetric<1>(domain, "cc_fan_speed", MetricType::Statistic),
    ambientTemp = new FloatMetric<1>(domain, "ambient_temp", MetricType::Statistic, Unit::Celsius, Precision::Low),
    
    /* Vehicle Status */
    turnSignal = new IntMetric<1>(domain, "turn_signal", MetricType::Statistic),
    headlights = new IntMetric<1>(domain, "headlights", MetricType::Statistic),
    parkBrake = new IntMetric<1>(domain, "park_brake", MetricType::Statistic),
    locked = new IntMetric<1>(domain, "locked", MetricType::Statistic),

    /* Charging */
    chargeMode = new IntMetric<1>(domain, "chg_mode", MetricType::Statistic),
    slowChargeCount = new IntMetric<1>(domain, "chg_slow_count", MetricType::Statistic),
    fastChargeCount = new IntMetric<1>(domain, "chg_fast_count", MetricType::Statistic),
  });
  
  static const uint8_t emptyReq[8] = {};
  genericWakeTask = new PollTask("generic_wake", mainBus, 0x682, emptyReq, 1);
  genericWakeTask->minAttemptDuration = 50;

  // This task spoofs the BCM wake up signal which causes some ECUs to come out of sleep 
  // mode and begin communicating.
  static const uint8_t gatewayWakeReq[8] = {0x00, 0x03};
  gatewayWakeTask = new PollTask(
    "gateway_wake", mainBus, 0x35D, gatewayWakeReq, sizeof(gatewayWakeReq)
  );
  gatewayWakeTask->minAttemptDuration = 50;

  // This task attempts to keep the bus awake by continuously sending wake requests.
  keepAwakeTask = new MultiTask("keep_awake");
  keepAwakeTask->add(0, genericWakeTask);
  keepAwakeTask->add(0, gatewayWakeTask);
  // keepAwakeTask->minAttemptDuration = 50;
  keepAwakeTask->mode = TaskMode::RepeatUntilStopped;
  
  // This task requests battery energy stats from the BMS/LBC.
  static const uint8_t bmsEnergyReq[8] = {0x02, 0x21, 0x01};
  bmsEnergyTask = new PollTask("bms_energy", mainBus, ID_LBC_REQ, bmsEnergyReq, sizeof(bmsEnergyReq));
  bmsEnergyTask->configureResponse(ID_LBC_RES, 6);
  bmsEnergyTask->maxAttemptDuration = 500;
  registerTask(bmsEnergyTask);

  bmsEnergyTaskWakeful = new MultiTask("bms_energy_wakeful");
  bmsEnergyTaskWakeful->add(0, keepAwakeTask, false);
  bmsEnergyTaskWakeful->add(0, bmsEnergyTask);
  registerTask(bmsEnergyTaskWakeful);

  static const uint8_t bmsHealthReq[8] = {0x02, 0x21, 0x61};
  bmsHealthTask = new PollTask("bms_health", mainBus, ID_LBC_REQ, bmsHealthReq, sizeof(bmsHealthReq));
  bmsHealthTask->configureResponse(ID_LBC_RES, 1);
  bmsHealthTask->maxAttemptDuration = 500;
  bmsHealthTask->maxAttempts = 4;
  registerTask(bmsHealthTask);

  static const uint8_t diagStartReq[8] = {0x02, 0x10, 0xC0}; // StartDiagnosticSession
  // static const uint8_t diagExtendReq[8] = {0x02, 0x3E, 0x00}; // TesterPresent
  static const uint8_t diagEndReq[8] = {0x02, 0x10, 0x81};

  vcmDiagTask = new PollTask(
    "vcm_diag", mainBus, ID_VCM_REQ, diagStartReq, sizeof(diagStartReq)
  );
  vcmDiagTask->configureResponse(ID_VCM_RES, 1);
  vcmDiagTask->maxAttemptDuration = 500;
  registerTask(vcmDiagTask);

  bcmDiagTask = new PollTask(
    "bcm_diag", mainBus, ID_BCM_REQ, diagStartReq, sizeof(diagStartReq)
  );
  bcmDiagTask->configureResponse(ID_BCM_RES, 1);
  bcmDiagTask->maxAttempts = 2;
  bcmDiagTask->maxAttemptDuration = 250;
  registerTask(bcmDiagTask);

  bcmDiagEndTask = new PollTask(
    "bcm_diag_end", mainBus, ID_BCM_REQ, diagEndReq, sizeof(diagEndReq)
  );
  bcmDiagEndTask->configureResponse(ID_BCM_RES, 1);
  bcmDiagEndTask->maxAttemptDuration = 500;
  registerTask(bcmDiagEndTask);

  static const uint8_t slowChargeCountReq[8] = {0x03, 0x22, 0x12, 0x05};
  slowChargeCountTask = new PollTask(
    "slow_charge_count", mainBus, ID_VCM_REQ, slowChargeCountReq, sizeof(slowChargeCountReq)
  );
  slowChargeCountTask->configureResponse(ID_VCM_RES, 1);
  slowChargeCountTask->maxAttemptDuration = 500;
  registerTask(slowChargeCountTask);

  static const uint8_t quickChargeCountReq[8] = {0x03, 0x22, 0x12, 0x03};
  quickChargeCountTask = new PollTask(
    "quick_charge_count", mainBus, ID_VCM_REQ, quickChargeCountReq, sizeof(quickChargeCountReq)
  );
  quickChargeCountTask->configureResponse(ID_VCM_RES, 1);
  quickChargeCountTask->maxAttemptDuration = 500;
  registerTask(quickChargeCountTask);
  
  chargeCountTask = new MultiTask("charge_count");
  chargeCountTask->add(0, vcmDiagTask);
  chargeCountTask->add(1, slowChargeCountTask);
  chargeCountTask->add(2, quickChargeCountTask);
  registerTask(chargeCountTask);

  static const uint8_t chargeModeReq[8] = {0x03, 0x22, 0x11, 0x4E};
  chargeModeTask = new PollTask(
    "charge_mode", mainBus, ID_VCM_REQ, chargeModeReq, sizeof(chargeModeReq)
  );
  chargeModeTask->configureResponse(ID_VCM_RES, 1);
  chargeModeTask->maxAttemptDuration = 500;
  registerTask(chargeModeTask);

  chargeModeTaskWakeful = new MultiTask("charge_mode_wakeful");
  chargeModeTaskWakeful->add(0, genericWakeTask);
  chargeModeTaskWakeful->add(1, vcmDiagTask);
  chargeModeTaskWakeful->add(2, chargeModeTask);
  registerTask(chargeModeTaskWakeful);

  static const uint8_t chargePortReq[8] = {0x00, 0x03, 0x00, 0x00, 0x00, 0x08};
  PollTask *chargePortReqTask = new PollTask(
    "charge_port_req", mainBus, 0x35D, chargePortReq, sizeof(chargePortReq)
  );
  chargePortReqTask->minAttemptDuration = 50;
  chargePortReqTask->minAttempts = 4;

  chargePortTask = new MultiTask("charge_port");
  chargePortTask->add(0, genericWakeTask);
  chargePortTask->add(1, chargePortReqTask);
  registerTask(chargePortTask);

  static const uint8_t preconStartReq[] = {0x4E, 0x08, 0x12, 0x00};
  PollTask *preconStartReqTask = new PollTask("cc_on_req", mainBus, ID_TCU, preconStartReq, sizeof(preconStartReq));
  preconStartReqTask->minAttempts = 10;
  preconStartReqTask->minAttemptDuration = 100;

  preconStartTask = new MultiTask("cc_on");
  preconStartTask->add(0, genericWakeTask);
  preconStartTask->add(1, preconStartReqTask);
  preconStartTask->minAttemptDuration = 2000;
  registerTask(preconStartTask);

  static const uint8_t preconStopReq[] = {0x56, 0x00, 0x01, 0x00};
  PollTask *preconStopReqTask = new PollTask("cc_off_req", mainBus, ID_TCU, preconStopReq, sizeof(preconStopReq));
  preconStopReqTask->minAttempts = 10;
  preconStopReqTask->minAttemptDuration = 100;

  preconStopTask = new MultiTask("cc_off");
  preconStopTask->add(0, genericWakeTask);
  preconStopTask->add(1, preconStopReqTask);
  registerTask(preconStopTask);

  static const uint8_t tcuIdleTaskReq[4] = {0x86};
  tcuIdleTask = new PollTask(
    "tcu_idle", mainBus, ID_TCU, tcuIdleTaskReq, sizeof(tcuIdleTaskReq)
  );
  tcuIdleTask->maxAttemptDuration = 0;
  registerTask(tcuIdleTask);
  
  static const uint8_t wipersReq[8] = {0x00, 0x03, 0x40};
  wipersTask = new PollTask(
    "wipers", mainBus, 0x35D, wipersReq, sizeof(wipersReq)
  );
  wipersTask->minAttempts = 4;
  wipersTask->minAttemptDuration = 50;
  registerTask(wipersTask);

  static const uint8_t headlightsReq[8] = {0x04, 0x30, 0x3B, 0x20, 0x01};
  PollTask *headlightsReqTask = new PollTask("headlights_req", mainBus, ID_BCM_REQ, headlightsReq, sizeof(headlightsReq));
  headlightsTask = new MultiTask("headlights");
  headlightsTask->add(0, genericWakeTask);
  headlightsTask->add(1, gatewayWakeTask);
  headlightsTask->add(2, bcmDiagTask);
  headlightsTask->add(3, headlightsReqTask);
  registerTask(headlightsTask);

  static const uint8_t parkingLightsReq[8] = {0x04, 0x30, 0x3A, 0x20, 0x01};
  PollTask *parkingLightsReqTask = new PollTask("parking_lights_req", mainBus, ID_BCM_REQ, parkingLightsReq, sizeof(parkingLightsReq));
  parkingLightsTask = new MultiTask("parking_lights");
  parkingLightsTask->add(0, genericWakeTask);
  parkingLightsTask->add(1, gatewayWakeTask);
  parkingLightsTask->add(2, bcmDiagTask);
  parkingLightsTask->add(3, parkingLightsReqTask);
  registerTask(parkingLightsTask);

  // static const uint8_t rightTurnSignalReq[8] = {0x04, 0x30, 0x2F, 0x20, 0x01};
  // PollTask *rightTurnSignalReqTask = new PollTask("right_turn_signal_req", mainBus, ID_BCM_REQ, rightTurnSignalReq, sizeof(rightTurnSignalReq));
  // rightTurnSignalReqTask->minAttemptDuration = 500;

  // static const uint8_t leftTurnSignalReq[8] = {0x04, 0x30, 0x2F, 0x20, 0x02};
  // PollTask *leftTurnSignalReqTask = new PollTask("left_turn_signal_req", mainBus, ID_BCM_REQ, leftTurnSignalReq, sizeof(leftTurnSignalReq));  
  // leftTurnSignalReqTask->minAttemptDuration = 500;

  // turnSignalAlternateTask = new MultiTask("turn_signal_alternate");
  // // turnSignalAlternateTask->add(0, genericWakeTask);
  // // turnSignalAlternateTask->add(1, gatewayWakeTask);
  // // turnSignalAlternateTask->add(2, bcmDiagTask);
  // turnSignalAlternateTask->add(0, leftTurnSignalReqTask);
  // turnSignalAlternateTask->add(1, rightTurnSignalReqTask);
  // turnSignalAlternateTask->minAttempts = 5;
  // registerTask(turnSignalAlternateTask);
  
  static const uint8_t exteriorBeeperReq[8] = {0x04, 0x30, 0x08, 0x20, 0x01};
  PollTask *exteriorBeeperReqTask = new PollTask("exterior_beeper_req", mainBus, ID_BCM_REQ, exteriorBeeperReq, sizeof(exteriorBeeperReq));  
  exteriorBeeperReqTask->minAttemptDuration = 1000;

  exteriorBeeperTask = new MultiTask("exterior_beeper");
  exteriorBeeperTask->add(0, genericWakeTask);
  exteriorBeeperTask->add(1, gatewayWakeTask);
  exteriorBeeperTask->add(2, bcmDiagTask);
  exteriorBeeperTask->add(3, exteriorBeeperReqTask);
  exteriorBeeperTask->add(4, bcmDiagEndTask);
  registerTask(exteriorBeeperTask);  

  // Trigger an update event to handle the loaded model variant parameter.
  metricUpdated(modelVariant);

  // Halt cabin preconditioning to prevent potential battery drain.
  // An ESP reboot would cause the system to lose track of the timer,
  // potentially leaving preconditioning active for a very long time.
  runTask(preconStopTask);
}

void VehicleNissanLeaf::loop()
{
  Vehicle::loop();

  uint32_t now = millis();

  if (preconActive) 
  {
    uint32_t preconElapsedTime = now - preconStartMillis;

    // Automatically halt cabin preconditioning if left on for too long
    if (preconElapsedTime >= PRECON_AUTO_OFF_MS)
    {
      runTask(preconStopTask);
      preconActive = false;
    }
    // Turn on wipers after delay if ambient temperature within specified range
    else if (!preconWipersActive && preconElapsedTime >= PRECON_WIPERS_DEFER_MS && ambientTemp->isValid() && wiperTempMin->isValid() && wiperTempMax->isValid())
    {
      float temperature = ambientTemp->getValue();
      int minTemp = wiperTempMin->getValue();
      int maxTemp = wiperTempMax->getValue();

      if (temperature >= minTemp && temperature < maxTemp)
      {
        preconWipersActive = true;
        setTaskInterval(wipersTask, PRECON_WIPERS_INTERVAL_MS);
      }
    }
  }

  if (lockButtonComboCounter > 0 && now - lastLockMillis >= PRECON_KEYFOB_COMBO_TIMEOUT)
  {
    lockButtonComboCounter = 0;
  }
}

void VehicleNissanLeaf::processFrame(CanBus *bus, const uint32_t &id, uint8_t *data)
{
  detectModelVariant(id);

  if (bus == mainBus)
  {
    if (id == 0x002) // Steering
    {
      // Cast to int16_t so value becomes negative when turning left.
      int16_t rawSteeringAngle = data[0] | (data[1] << 8);

      steeringAngle->setValue(constrain(rawSteeringAngle / 6000.0, -1, 1));
    } 
    else if (id == 0x60D) // BCM (Body Control Module)
    {
      ignition->setValue(((data[1] >> 1) & 0x03) >= 2);
      locked->setValue((data[2] & 0x08) > 0);
    }
    else if (id == 0x421) // Instrument Panel Shifter
    {
      byte rawGear = data[0];
      
      if (rawGear == 16) // Reverse
      {
        gear->setValue(1);
      }
      else if (rawGear == 24) // Neutral
      {
        gear->setValue(2);
      }
      else if (rawGear == 32 || rawGear == 56) // Drive or B/Eco
      {
        gear->setValue(3);
      } 
      else // Park
      {
        gear->setValue(0);
      }
    }
    else if (id == 0x260) // Data for instrumentation cluster
    {
      if (modelVariant->isValid())
      {
        // Here we use the instrument cluster 'power bubble' data to calculate motor power.
        // The format of this message varies depending on model variant (tested on MY2011 and MY2017).
        // I'm assuming that MY2013 and later all have the new format, but this needs further testing.

        bool isNewFormat = modelVariant->getValue() >= MODEL_AZE0_0;
        uint16_t offset = isNewFormat ? 2000 : 400; // Value at rest (0 kW)

        // Get raw power and make zero the midpoint (usage is positive, regen is negative).
        int32_t rawPower = ((data[2] << 4) | (data[3] >> 4)) - offset;
        float scalar = 0;

        if (isNewFormat)
        {
          // Scalar of 0.05 for consumption and 0.015 for regen.
          scalar = (rawPower > 0) ? 0.05 : 0.015;
        }
        else
        {
          // Scalar of 0.125 for consumption and regen.
          scalar = 0.125;
        }

        motorPower->setValue(rawPower * scalar);
      }
    }
    else if (id == 0x284) // ABS Module
    {
      float frontRightSpeed = ((data[0] << 8) | data[1]) / 208.0;
      float frontLeftSpeed = ((data[2] << 8) | data[3]) / 208.0;

      speed->setValue((frontRightSpeed + frontLeftSpeed) / 2.0);
    }
    else if (id == 0x358) // Indicators (BCM)
    {
      turnSignal->setValue((data[2] & 0x06) / 2);
    }
    else if (id == 0x625) // Headlights (BCM)
    {
      // 2nd byte:
      // 0x40 = parking lights on
      // 0x60 = headlights on
      // TODO: Add metric state for parking lights.
      
      // headlights->setValue(data[1] != 0x00);
      headlights->setValue((data[1] & 0x20) != 0x00);
    }
    else if (id == 0x54B) // A/C Auto Amp
    {
      hvacStatus->setValue((data[1] & 0x40) == 0x40);
      hvacFanSpeed->setValue(data[4] >> 3);
    }
    else if (id == 0x510) // A/C Auto Amp
    { 
      if (data[7] != 0xff)
      {
        ambientTemp->setValue((data[7] / 2.0) - 40);
      }

      hvacPower->setValue(((data[3] >> 1) & 0x3F) * 0.25);
      auxPower->setValue(((data[4] >> 3) & 0x1F) * 0.1);
      chargeMode->setValue(data[1] & 0x07);
    }
    else if (id == 0x551) // Cruise Control
    {
      uint8_t status = (data[5] >> 4) & 0x07;
      switch (status)
      {
        case 5: // Ready
          status = 1;
          break;

        case 4: // Engaged
          status = 2;
          break;

        default:
          status = 0;
      }
      cruiseStatus->setValue(status);

      uint8_t speed = data[4];
      if (speed < 254)
      {
        speed *= 0.91; // Convert to real speed
        cruiseSpeed->setValue(speed);
      }
      else
      {
        cruiseSpeed->nullify();
      }
    }
    else if (id == 0x5C0) // Lithium Battery Controller (500ms)
    {
      // Battery Temperature as reported by the LBC. Effectively has only
      // 7-bit precision, as the bottom bit is always 0.
      if ((data[0] >> 6) == 1) 
      {
        batteryTemp->setValue((data[2] / 2.0) - 40);
      }
    }
    else if (id == 0x5C5) // Parking Brake & Odometer
    {
      parkBrake->setValue((data[0] & 0x04) == 0x04);
      odometer->setValue((data[1] << 16) | (data[2] << 8) | data[3]);
      if (tripInProgress) 
      { 
        tripDistance->setValue(odometer->getValue() - odometerAtLastCharge);

        int16_t idealRemainingRange = rangeAtLastCharge - tripDistance->getValue();
        tripEfficiency->setValue(range->getValue() - idealRemainingRange);
      }
    }
    else if (id == 0x351)
    {
      if ((data[1] & 0x40) != 0x00)
      {
        if (!lockButtonPressed && ignition->isValid() && ignition->getValue() == 0)
        {
          lockButtonPressed = true;
          lastLockMillis = millis();

          if (++lockButtonComboCounter >= 3)
          {
            if (!preconActive)
            {
              runTask(exteriorBeeperTask);
              runTask(preconStartTask);
              runTask(headlightsTask);
            }
            else
            {
              runTask(preconStopTask);
            }
            lockButtonComboCounter = 0;
          }
        }
      }
      else
      {
        lockButtonPressed = false;
      }
    }
  }
}

void VehicleNissanLeaf::onTaskRun(Task *task)
{
  if (task == preconStartTask) 
  {
    preconStartMillis = millis();
    preconActive = true;
  }
  else if (task == preconStopTask || task == tcuIdleTask)
  {
    preconActive = false;
    preconWipersActive = false;
    setTaskInterval(wipersTask, 0);
  }
}

void VehicleNissanLeaf::onTaskEnd(Task *task)
{
  if ((task == chargeModeTask || task == chargeModeTaskWakeful) && !task->isSuccessful()) {
    chargeMode->setValue(0);
  }
}

bool VehicleNissanLeaf::onPollResponse(Task *task, uint8_t **frames)
{
  if (task == bmsEnergyTask)
  {
    float newSoc = (modelVariant->getValue() >= MODEL_ZE1) ? 
      ((frames[4][7] << 16) | (frames[5][1] << 8) | frames[5][2]) / 10000.0f :
      ((frames[4][5] << 16) | (frames[4][6] << 8) | frames[4][7]) / 10000.0f;

    if (newSoc >= 0 && newSoc <= 100) soc->setValue(newSoc);

    float batteryCapacityAh = (modelVariant->getValue() >= MODEL_ZE1) ? 
      ((frames[5][4] << 16) | (frames[5][5] << 8) | frames[5][6]) / 10000.0f :
      ((frames[5][2] << 16) | (frames[5][3] << 8) | frames[5][4]) / 10000.0f;
    
    batteryCapacity->setValue(batteryCapacityAh * NOMINAL_PACK_VOLTAGE / 1000.0f); // Convert Ah to kWh

    // Perform simple range calculation based on energy remaining.
    // TODO: Calculate based on driving efficiency.
    float remainingEnergy = (batteryCapacity->getValue() * soc->getValue() / 100.0f) - RESERVED_CAPACITY_KWH;
    remainingEnergy = max(remainingEnergy, 0.0f);
    range->setValue((int32_t)(remainingEnergy * KM_PER_KWH));

    batteryVoltage->setValue(((frames[3][1] << 8) | frames[3][2]) / 100.0);

    if (chargeMode->isValid() && chargeMode->getValue() > 0)
    {
      int32_t rawCurrent = (frames[1][3] << 24) | (frames[1][4] << 16 | ((frames[1][5] << 8) | frames[1][6]));
      if (rawCurrent & 0x8000000 == 0x8000000) 
      {
        rawCurrent = rawCurrent | -0x100000000;
      }

      float current = (rawCurrent > 0) ? (rawCurrent / 1024.0) : 0;
      chargePower->setValue((batteryVoltage->getValue() * current) / 1000.0);
    }
  }
  else if (task == bmsHealthTask) 
  {
    if ((frames[0][0] & 0xF0) != 0x10 || frames[0][3] != 0x61) return false;
    
    soh->setValue((frames[0][6] << 8 | frames[0][7]) / 100.0f);
  }
  else if (task == chargeModeTask)
  {
    chargeMode->setValue(frames[0][4]);
  }
  else if (task == quickChargeCountTask)
  {
    fastChargeCount->setValue((frames[0][4] << 8) | frames[0][5]);
  }
  else if (task == slowChargeCountTask)
  {
    slowChargeCount->setValue((frames[0][4] << 8) | frames[0][5]);
  }

  return true;
}

void VehicleNissanLeaf::metricUpdated(Metric *metric)
{
  /* Individual Metrics */
  if (metric == modelVariant)
  {
    bool hasChargePortActuator = modelVariant->isValid() && modelVariant->getValue() >= MODEL_AZE0_0;
    chargePortTask->setEnabled(hasChargePortActuator);

    // Remote climate only works on leafs with the new TCU on CAR-CAN.
    bool supportsPreconditioning = modelVariant->isValid() && modelVariant->getValue() >= MODEL_AZE0_2;
    preconStartTask->setEnabled(supportsPreconditioning);
    preconStopTask->setEnabled(supportsPreconditioning);
    tcuIdleTask->setEnabled(supportsPreconditioning);

    // Newer leafs wake up the CAR-CAN when charging starts and finishes.
    // This allows for passive charge status detection (no polling necessary).
    // I assume this is only for AZE0-2...
    bool mustPollForChargeMode = modelVariant->isValid() && modelVariant->getValue() < MODEL_AZE0_2;
    chargeModeTaskWakeful->setEnabled(mustPollForChargeMode);
  }
  else if (metric == ignition)
  {
    bool carOn = ignition->isValid() && ignition->getValue();

    setTaskInterval(bmsEnergyTaskWakeful, carOn ? 5000 : 2*60*1000);
    bmsEnergyTask->maxAttempts = carOn ? 3 : 10;

    setTaskInterval(bmsHealthTask, carOn ? 5*60*1000 : 0);

    setTaskInterval(tcuIdleTask, carOn ? 1000 : 0);
    setTaskInterval(chargeCountTask, carOn ? 5*60*1000 : 0);
    setTaskInterval(chargeModeTaskWakeful, carOn ? 0 : 5*60*1000);

    genericWakeTask->setEnabled(!carOn);
    gatewayWakeTask->setEnabled(!carOn);
    keepAwakeTask->setEnabled(!carOn);
  }
  else if (metric == gear)
  {
    bool notInPark = gear->getValue() > 0;
    if (notInPark) startTrip();
  }
  else if (metric == chargeMode)
  {
    bool charging = chargeMode->isValid() && chargeMode->getValue();
    if (charging)
    {
      endTrip();
    }
    else
    {
      chargePower->setValue(0.0);
    }
  }

  /* Multiple Metrics */
  if (metric == ignition || metric == chargeMode || metric == hvacStatus)
  {
    bool carOn = ignition->isValid() && ignition->getValue();
    bool hvacOn = hvacStatus->isValid() && hvacStatus->getValue();
    bool charging = chargeMode->isValid() && chargeMode->getValue();

    bmsEnergyTaskWakeful->setEnabled(carOn || hvacOn || charging);
  }
  else if (metric == motorPower || metric == hvacPower || metric == auxPower)
  {
    netPower->setValue(motorPower->getValue() + hvacPower->getValue() + auxPower->getValue());
  }
}

void VehicleNissanLeaf::detectModelVariant(const uint32_t &frameId) 
{
  if (!modelVariant->isNull) return;

  switch (frameId) 
  {
    case 0x1CA: // Unique to ZE0
      modelVariant->setValue(MODEL_ZE0);
      break;
    
    // TODO: Detect AZE0 variants
  }
}

void VehicleNissanLeaf::runHomeTasks()
{
  if (soc->getValue() < 70 && tripDistance->getValue() >= 5 && !locked->getValue())
  {
    log_i("Automatically opening charge port");
    runTask(chargePortTask);
  }

  endTrip();
}

void VehicleNissanLeaf::startTrip()
{
  if (tripInProgress) return;
  if (!range->isValid() || !odometer->isValid()) return;

  tripInProgress = true;
  tripDistance->setValue(0);
  tripEfficiency->setValue(0);
  rangeAtLastCharge = range->getValue();
  odometerAtLastCharge = odometer->getValue();
}

void VehicleNissanLeaf::endTrip()
{
  tripInProgress = false;
  tripDistance->setValue(0);
  tripEfficiency->nullify();
  rangeAtLastCharge = 0;
  odometerAtLastCharge = 0;
}

void VehicleNissanLeaf::lightShowUpdate(uint8_t outputs)
{
  if (!mainBus) return;

  uint32_t now = millis();

  // The car may still be off when lightshow mode is enabled (WiFi is normally
  // only available with ignition off), so keep requesting the diagnostic
  // session until the BCM responds, then keep it alive with TesterPresent.
  if (!lightShowDiagActive)
  {
    if (!lightShowDiagStartSent || now - lightShowLastDiagMillis >= LIGHTSHOW_DIAG_RETRY_MS)
    {
      uint8_t diagStartReq[8] = {0x02, 0x10, 0xC0};
      mainBus->sendFrame(ID_BCM_REQ, diagStartReq, sizeof(diagStartReq));
      lightShowDiagStartSent = true;
      lightShowLastDiagMillis = now;
    }
    return;
  }

  if (now - lightShowLastDiagMillis >= LIGHTSHOW_DIAG_KEEPALIVE_MS)
  {
    uint8_t testerPresentReq[8] = {0x02, 0x3E, 0x00};
    mainBus->sendFrame(ID_BCM_REQ, testerPresentReq, sizeof(testerPresentReq));
    lightShowLastDiagMillis = now;
  }

  uint8_t headlightMode = 0;
  if ((outputs & LIGHTSHOW_OUTPUT_HIGH_BEAM) != 0)
  {
    headlightMode = 0x02;
  }
  else if ((outputs & LIGHTSHOW_OUTPUT_HEADLIGHTS) != 0)
  {
    headlightMode = 0x01;
  }

  if (headlightMode != lightShowHeadlightMode)
  {
    uint8_t headlightsReq[8] = {0x04, 0x30, 0x3B, 0x20, headlightMode};
    mainBus->sendFrame(ID_BCM_REQ, headlightsReq, sizeof(headlightsReq));
    lightShowHeadlightMode = headlightMode;
  }

  bool parkingLightsOn = (outputs & LIGHTSHOW_OUTPUT_PARKING_LIGHTS) != 0;
  if (parkingLightsOn != lightShowParkingLightsOn)
  {
    uint8_t parkingLightsReq[8] = {0x04, 0x30, 0x3A, 0x20, (uint8_t)(parkingLightsOn ? 0x01 : 0x00)};
    mainBus->sendFrame(ID_BCM_REQ, parkingLightsReq, sizeof(parkingLightsReq));
    lightShowParkingLightsOn = parkingLightsOn;
  }

  uint8_t indicatorMode = 0;
  if ((outputs & LIGHTSHOW_OUTPUT_RIGHT_INDICATOR) != 0) indicatorMode |= 0x01;
  if ((outputs & LIGHTSHOW_OUTPUT_LEFT_INDICATOR) != 0) indicatorMode |= 0x02;
  if (indicatorMode != lightShowIndicatorMode)
  {
    uint8_t indicatorsReq[8] = {0x04, 0x30, 0x2F, 0x20, indicatorMode};
    mainBus->sendFrame(ID_BCM_REQ, indicatorsReq, sizeof(indicatorsReq));
    lightShowIndicatorMode = indicatorMode;
  }

  // Wipers are controlled by overwriting the passive BCM message. Each
  // command triggers a wipe, so resend periodically while the channel is on.
  bool wipersOn = (outputs & LIGHTSHOW_OUTPUT_WIPERS) != 0;
  if (wipersOn && (!lightShowWipersOn || now - lightShowLastWiperMillis >= LIGHTSHOW_WIPER_INTERVAL_MS))
  {
    uint8_t wipersReq[8] = {0x00, 0x03, 0x40};
    mainBus->sendFrame(0x35D, wipersReq, sizeof(wipersReq));
    lightShowLastWiperMillis = now;
  }
  lightShowWipersOn = wipersOn;
}

void VehicleNissanLeaf::lightShowProcessFrame(uint32_t id, uint8_t *data)
{
  if (id == 0x60D) // BCM ignition status
  {
    bool carOn = ((data[1] >> 1) & 0x03) >= 2;
    if (!lightShowIgnitionSeen || carOn != lightShowCarOn)
    {
      lightShowIgnitionSeen = true;
      lightShowCarOn = carOn;

      // An ignition cycle resets the BCM diagnostic session and outputs.
      lightShowDiagActive = false;
      lightShowDiagStartSent = false;
      lightShowLastDiagMillis = 0;
      lightShowHeadlightMode = 0;
      lightShowParkingLightsOn = false;
      lightShowIndicatorMode = 0;
      lightShowWipersOn = false;
    }
  }
  else if (id == ID_BCM_RES)
  {
    // Positive response to StartDiagnosticSession: 50 C0.
    if (data[1] == 0x50 && data[2] == 0xC0)
    {
      lightShowDiagActive = true;
      lightShowDiagStartSent = false;
      lightShowLastDiagMillis = millis();
    }
  }
}

void VehicleNissanLeaf::lightShowEnd()
{
  if (!mainBus || !lightShowDiagActive) return;

  lightShowUpdate(0);

  uint8_t diagEndReq[8] = {0x02, 0x10, 0x81};
  mainBus->sendFrame(ID_BCM_REQ, diagEndReq, sizeof(diagEndReq));
  lightShowDiagActive = false;
  lightShowDiagStartSent = false;
  lightShowLastDiagMillis = 0;
}

void VehicleNissanLeaf::testCycle()
{
  uint32_t now = millis();

  if (now - ignition->lastUpdateMillis >= 20000)
  {
    ignition->setValue(!ignition->getValue());
  }

  if (ignition->getValue())
  {
    gear->setValue((gear->getValue() + 1) % 4);
    range->setValue((range->getValue() + 1) % 200);

    soh->setValue(64);
    chargeMode->setValue(0);
    hvacStatus->setValue(0);
    locked->setValue(false);
    batteryCapacity->setValue(22.45);
    odometer->setValue(123456);

    // batteryTemp->setValue(43.5);
    // batteryCapacity->setValue(27);
    // tripDistance->setValue(55);
    // tripEfficiency->setValue(-5);

    parkBrake->setValue(!parkBrake->getValue());
    headlights->setValue(!headlights->getValue());

    float socValue = soc->getValue() + 1.5;
    if (socValue > 100) socValue = 0;
    soc->setValue(socValue);

    float speedValue = speed->getValue() + 1.5;
    if (speedValue > 100) speedValue = 0;
    speed->setValue(speedValue);

    float powerValue = netPower->getValue() + 1.5;
    if (powerValue > 80) powerValue = 0;
    netPower->setValue(powerValue);
  
    float steeringValue = steeringAngle->getValue() + 0.2;
    if (steeringValue > 1) steeringValue = -1;
    steeringAngle->setValue(steeringValue);
  }
}