#pragma once

#include "vehicle.h"
#include "can/poll_task.h"
#include "can/multi_task.h"
#include "../metric/metric_float.h"

class VehicleNissanLeaf: public Vehicle 
{
  public:
    VehicleNissanLeaf();
    
    void begin() override;
    void loop() override;

    virtual void runHomeTasks();

    bool supportsLightShow() override { return true; }
    void lightShowUpdate(uint8_t outputs) override;
    void lightShowProcessFrame(uint32_t id, uint8_t *data) override;
    void lightShowEnd() override;

    CanBus *mainBus;

    IntMetric<1> *modelVariant;
    IntMetric<1> *wiperTempMin;
    IntMetric<1> *wiperTempMax;

    FloatMetric<1> *speed;    
    IntMetric<1> *gear;
    FloatMetric<1> *steeringAngle;
    IntMetric<1> *odometer;
    IntMetric<1> *tripDistance;
    IntMetric<1> *tripEfficiency;
    IntMetric<1> *cruiseStatus;
    IntMetric<1> *cruiseSpeed;

    FloatMetric<1> *soc;
    FloatMetric<1> *soh;
    IntMetric<1> *range;
    FloatMetric<1> *batteryVoltage;
    FloatMetric<1> *batteryCapacity;
    FloatMetric<1> *batteryTemp;

    FloatMetric<1> *netPower;
    FloatMetric<1> *motorPower;
    FloatMetric<1> *hvacPower;
    FloatMetric<1> *auxPower;
    FloatMetric<1> *chargePower;

    IntMetric<1> *hvacStatus;
    IntMetric<1> *hvacFanSpeed;
    FloatMetric<1> *ambientTemp;

    IntMetric<1> *turnSignal;
    IntMetric<1> *headlights;
    IntMetric<1> *parkBrake;
    IntMetric<1> *locked;

    IntMetric<1> *chargeMode;
    IntMetric<1> *slowChargeCount;
    IntMetric<1> *fastChargeCount;

  protected:
    void processFrame(CanBus *bus, const uint32_t &id, uint8_t *data) override;
    void onTaskRun(Task *task) override;
    void onTaskEnd(Task *task) override;
    bool onPollResponse(Task *task, uint8_t **frames) override;
    void metricUpdated(Metric *metric) override;
    void testCycle() override;

  private:
    void detectModelVariant(const uint32_t &frameId);

    void startTrip();
    void endTrip();

    bool tripInProgress = false;
    uint32_t odometerAtLastCharge = 0;
    uint16_t rangeAtLastCharge = 0;

    PollTask *genericWakeTask;
    PollTask *gatewayWakeTask;
    MultiTask *keepAwakeTask;
    
    PollTask *bmsEnergyTask;
    MultiTask *bmsEnergyTaskWakeful;
    PollTask *bmsHealthTask;

    PollTask *vcmDiagTask;
    PollTask *bcmDiagTask;
    PollTask *bcmDiagEndTask;
    
    PollTask *slowChargeCountTask;
    PollTask *quickChargeCountTask;
    MultiTask *chargeCountTask;

    PollTask *chargeModeTask;
    MultiTask *chargeModeTaskWakeful;

    MultiTask *chargePortTask;

    MultiTask *preconStartTask;
    MultiTask *preconStopTask;
    PollTask *tcuIdleTask;

    PollTask *wipersTask;
    MultiTask *headlightsTask;
    MultiTask *parkingLightsTask;
    // MultiTask *turnSignalAlternateTask;
    MultiTask *exteriorBeeperTask;

    bool preconActive = false;
    bool preconWipersActive = false;
    uint32_t preconStartMillis;

    bool lockButtonPressed = false;
    uint8_t lockButtonComboCounter = 0;
    uint32_t lastLockMillis = 0;

    bool lightShowDiagActive = false;
    bool lightShowDiagStartSent = false;
    uint32_t lightShowLastDiagMillis = 0;
    bool lightShowCarOn = false;
    bool lightShowIgnitionSeen = false;
    uint8_t lightShowHeadlightMode = 0;
    bool lightShowParkingLightsOn = false;
    uint8_t lightShowIndicatorMode = 0;
    bool lightShowWipersOn = false;
    uint32_t lightShowLastWiperMillis = 0;
};
