#include "WPalaControl.h"

#ifdef ESP8266
#define PALA_SERIAL Serial
#else
#define PALA_SERIAL Serial2
#endif

// broadcast application status (including MQTT connection status and last publish result) to web clients
void WPalaControl::broadcastMqttStatus()
{
  if (_ha.protocol != HaProtocol::Mqtt)
    return;

  JsonDocument status;
  fillStatusJSON(status);
  _sse.broadcast(status);
}

void WPalaControl::mqttConnectedCallback(bool firstConnection)
{
  // Subscribe command topic (<baseTopic>/cmd, for every MQTT type) ---
  char cmdTopic[MQTTMan::baseTopicSize + sizeof("/cmd")];
  snprintf_P(cmdTopic, sizeof(cmdTopic), PSTR("%s/cmd"), _mqttMan.getBaseTopic());

  if (firstConnection)
    _mqttMan.publish(cmdTopic, ""); // make empty publish only for firstConnection
  _mqttMan.subscribe(cmdTopic);

  // Subscribe to update/install topic -----------------------
  _mqttUpdate.subscribe(_mqttMan);

  // Subscribe to Home Assistant status topic and request discovery publish
  _mqttHassDiscovery.subscribe(_mqttMan, _ha.mqtt.hassDiscoveryEnabled, _ha.mqtt.hassDiscoveryPrefix);

  broadcastMqttStatus();
}

void WPalaControl::mqttDisconnectedCallback()
{
  // if MQTT is disconnected, MQTT Reconnection will publish "1" to connectedTopic
  _publishedStoveConnected = false;

  broadcastMqttStatus();
}

void WPalaControl::mqttMessageCallback(char *topic, uint8_t *payload, unsigned int length)
{
  // if topic is the command one (<baseTopic>/cmd)
  const char *baseTopic = _mqttMan.getBaseTopic();
  const size_t baseTopicLen = strlen(baseTopic);
  if (strncmp(topic, baseTopic, baseTopicLen) == 0 && strcmp_P(topic + baseTopicLen, PSTR("/cmd")) == 0)
  {
    // empty message: nothing to do (the topic emptied at the first connection, Home Assistant "Set timer" set to "Other")
    if (!length)
      return;

    String cmd;
    JsonDocument json;

    // convert payload to String cmd
    cmd.concat((char *)payload, length);

    // replace '+' by ' '
    cmd.replace('+', ' ');

    // execute Palazzetti command
    executePalaCmd(cmd, json, true);

    // publish json result to MQTT (<baseTopic>/result)
    char resTopic[MQTTMan::baseTopicSize + sizeof("/result")];
    snprintf_P(resTopic, sizeof(resTopic), PSTR("%s/result"), baseTopic);
    _mqttMan.publish(resTopic, json);
    return;
  }

  // Home Assistant restarted: republish discovery then states (not retained)
  if (_mqttHassDiscovery.handleMessage(topic, payload, length))
    return;

  // online firmware update requested on update/install
  _mqttUpdate.handleMessage(_mqttMan, topic, payload, length);
}

// Update the connected topic from the result of a stove command
void WPalaControl::mqttPublishStoveConnected(Palazzetti::CommandResult cmdResult)
{
  // ERROR is a refused or invalid command, possibly not even sent to the stove: it says nothing about connectivity
  if (cmdResult == Palazzetti::CommandResult::ERROR)
    return;

  bool stoveConnected = (cmdResult == Palazzetti::CommandResult::OK);

  // stove connection changed: publish Home Assistant discovery data again (stove device and entities)
  // (not on MQTT reconnection, the connection itself already requests it)
  if (_stoveConnected != stoveConnected)
  {
    _stoveConnected = stoveConnected;
    _mqttHassDiscovery.request();
  }

  if (_mqttMan.connected() && _publishedStoveConnected != stoveConnected)
  {
    // if Stove is connected, publish 2 to connected topic otherwise fallback to 1
    _mqttMan.publishToConnectedTopic((stoveConnected ? "2" : "1"));
    _publishedStoveConnected = stoveConnected;
  }
}

// Publish the DATA of a command result, depending on the MQTT type
// false when MQTT is not connected or when one of the publishes failed
bool WPalaControl::mqttPublishData(const __FlashStringHelper *palaCategory, const JsonDocument &jsonDoc)
{
  if (!_mqttMan.connected())
    return false;

  // category name copied from flash (4 letters: "STAT", "TMPS", ...)
  char category[8] = {0};
  strncpy_P(category, (PGM_P)palaCategory, sizeof(category) - 1);

  char topicBuf[MQTTMan::baseTopicSize + sizeof("/TIME/STOVE_DATETIME")]; // longest possible topic
  bool res = true;

  // Generic: one topic per value, <baseTopic>/<key>
  if (_ha.mqtt.type == HaMqttType::Generic)
  {
    for (JsonPairConst kv : jsonDoc["DATA"].as<JsonObjectConst>())
    {
      // prepare topic
      snprintf(topicBuf, sizeof(topicBuf), "%s/%s", _mqttMan.getBaseTopic(), kv.key().c_str());
      // prepare value
      const char *val = kv.value().as<const char *>(); // try to get value as string
      // publish to MQTT
      res &= val ? _mqttMan.publish(topicBuf, val) : _mqttMan.publish(topicBuf, kv.value());
    }
  }

  // GenericJson: the whole DATA object, <baseTopic>/<category>
  if (_ha.mqtt.type == HaMqttType::GenericJson)
  {
    // prepare topic
    snprintf(topicBuf, sizeof(topicBuf), "%s/%s", _mqttMan.getBaseTopic(), category);
    // publish to MQTT
    res = _mqttMan.publish(topicBuf, jsonDoc["DATA"]);
  }

  // GenericCategorized: one topic per value, <baseTopic>/<category>/<key>
  if (_ha.mqtt.type == HaMqttType::GenericCategorized)
  {
    int prefixLen = snprintf(topicBuf, sizeof(topicBuf), "%s/%s/", _mqttMan.getBaseTopic(), category);
    for (JsonPairConst kv : jsonDoc["DATA"].as<JsonObjectConst>())
    {
      // prepare topic
      snprintf(topicBuf + prefixLen, sizeof(topicBuf) - prefixLen, "%s", kv.key().c_str());
      // prepare value
      const char *val = kv.value().as<const char *>(); // try to get value as string
      // publish to MQTT
      res &= val ? _mqttMan.publish(topicBuf, val) : _mqttMan.publish(topicBuf, kv.value());
    }
  }

  return res;
}

// Home Assistant entities of the WPalaControl device
void WPalaControl::mqttAddHassEntities(HassDevice &hassDevice)
{
  // Time source sensor: where the WPalaControl time comes from (clocksrc of the status, see clockSource)
  JsonDocument json;
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor." CUSTOM_APP_MODEL "_time_source\","
                          "\"entity_category\":\"diagnostic\","
                          "\"icon\":\"mdi:clock-check-outline\","
                          "\"name\":\"Time source\","
                          "\"object_id\":\"" CUSTOM_APP_MODEL "_time_source\","
                          "\"state_topic\":\"~/App\","
                          "\"value_template\":\"{{ {'ntp':'Network time','wpalacontrol':'WPalaControl clock','stove':'Stove clock','none':'Unknown'}"
                          ".get(value_json.clocksrc, value_json.clocksrc) }}\""
                          "}"));
  hassDevice.addEntity(json, F("sensor"), F("TimeSource"));
}

bool WPalaControl::mqttPublishHassDiscovery()
{
  // ---------- Main Device (Core, WiFi and MQTT entities) ----------

  String uniqueIdPrefix;
  if (!mqttPublishHassMainDevice(_mqttMan, _ha.mqtt.hassDiscoveryPrefix, uniqueIdPrefix))
    return false;

  // ---------- Get Stove Device data ----------

  if (!_Pala.isInitialized())
    return true;

  Palazzetti::StaticData staticData;
  Palazzetti::AllStatusData allStatusData;

  // read static data from stove
  if (Palazzetti::CommandResult::OK != _Pala.getStaticData(staticData))
    return false;

  // get all status as already known by the library, without reading the stove:
  // only SETP (0 when the stove has no setpoint) and FANLMINMAX[2..5] (stove configuration) are used below
  if (Palazzetti::CommandResult::OK != _Pala.getAllStatus(false, allStatusData))
    return false;

  // ---------- Stove Device ----------

  // prepare unique id prefix for Stove
  String uniqueIdPrefixStove = F(CUSTOM_APP_MODEL "_");
  uniqueIdPrefixStove += staticData.SN;

  // prepare Stove device JSON (via the main device)
  JsonDocument json;
  deserializeJson(json, F("{"
                          "\"configuration_url\":\"http://" CUSTOM_APP_MODEL ".local\","
                          "\"name\":\"Stove\""
                          "}"));
  json[F("identifiers")][0] = uniqueIdPrefixStove;
  json[F("model")] = String(staticData.MOD);
  json[F("sw_version")] = String(staticData.VER) + F(" (") + staticData.FWDATE + ')';
  json[F("via_device")] = uniqueIdPrefix;
  String device;
  serializeJson(json, device); // serialize to device String

  json.clear();

  // ----- Stove Entities -----

  // when stove is connected the value is 2, so the availability is "online" when value > 1
  return mqttPublishHassDevice(_mqttMan, _ha.mqtt.hassDiscoveryPrefix, uniqueIdPrefixStove, device,
                               F("{\"topic\":\"~/connected\",\"value_template\":\"{{ iif((value | int(0)) > 1, 'online', 'offline') }}\"}"),
                               [this, &staticData, &allStatusData](HassDevice &hassDevice)
                               { mqttAddStoveHassEntities(hassDevice, staticData, allStatusData); });
}

void WPalaControl::mqttAddStoveHassEntities(HassDevice &hassDevice, const Palazzetti::StaticData &staticData, const Palazzetti::AllStatusData &allStatusData)
{
  JsonDocument json;

  // Helper: sets value_template only when relevant (GenericJson type).
  auto setValueTemplate = [&](const String &field)
  {
    if (_ha.mqtt.type == HaMqttType::GenericJson)
      json[F("value_template")] = String(F("{{ value_json.")) + field + F(" }}");
  };

  // Helper: sets a template key, substituting {v} with "value" (Generic) or "value_json.FIELD" (GenericJson).
  auto setTemplateField = [&](const __FlashStringHelper *key,
                              const __FlashStringHelper *field,
                              const __FlashStringHelper *tpl)
  {
    String s(tpl);
    if (_ha.mqtt.type == HaMqttType::GenericJson)
      s.replace(F("{v}"), String(F("value_json.")) + field);
    else if (_ha.mqtt.type == HaMqttType::Generic || _ha.mqtt.type == HaMqttType::GenericCategorized)
      s.replace(F("{v}"), F("value"));
    json[key] = s;
  };

  // Helper lambda to get state topic based on MQTT type
  //   Generic:            ~/FIELD
  //   GenericJson:        ~/CATEGORY
  //   GenericCategorized: ~/CATEGORY/FIELD
  auto getStateTopic = [&](const String &category, const String &field) -> String
  {
    switch (_ha.mqtt.type)
    {
    case HaMqttType::Generic:
      return String(F("~/")) + field;
    case HaMqttType::GenericJson:
      return String(F("~/")) + category;
    case HaMqttType::GenericCategorized:
      return String(F("~/")) + category + F("/") + field;
    }
    return String();
  };

  // calculate flags (https://github.com/palazzetti/palazzetti-sdk-asset-parser-python/blob/main/palazzetti_sdk_asset_parser/data/asset_parser.json)
  bool hasSetPoint = (allStatusData.SETP != 0);
  bool hasFineSetPoint = (_fineSetPoint && staticData.FLUID == 0);
  bool hasPower = (staticData.STOVETYPE != 8);
  bool hasOnOff = (staticData.STOVETYPE != 7 && staticData.STOVETYPE != 8);
  bool hasRoomFan = (staticData.FAN2TYPE > 1);
  bool hasFan3 = (staticData.FAN2TYPE > 3); // Fan order is not the expected one
  bool ifFan3SwitchEntity = (allStatusData.FANLMINMAX[2] == 0 && allStatusData.FANLMINMAX[3] == 1);
  bool hasFan4 = (staticData.FAN2TYPE > 2); // Fan order is not the expected one
  bool ifFan4SwitchEntity = (allStatusData.FANLMINMAX[4] == 0 && allStatusData.FANLMINMAX[5] == 1);
  bool isAirType = (staticData.STOVETYPE == 1 || staticData.STOVETYPE == 3 || staticData.STOVETYPE == 5 || staticData.STOVETYPE == 7 || staticData.STOVETYPE == 8);
  bool isHydroType = (staticData.STOVETYPE == 2 || staticData.STOVETYPE == 4 || staticData.STOVETYPE == 6);
  bool hasFanAuto = (staticData.FAN2MODE == 2 || staticData.FAN2MODE == 3);

  //
  // Connectivity entity
  //

  // prepare payload for Stove connectivity sensor
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"binary_sensor.stove_connectivity\","
                          "\"device_class\":\"connectivity\","
                          "\"entity_category\":\"diagnostic\","
                          "\"object_id\":\"stove_connectivity\","
                          "\"state_topic\":\"~/connected\","
                          "\"value_template\": \"{{ iif((value | int(0)) > 1, 'ON', 'OFF') }}\""
                          "}"));
  // add to the stove device
  hassDevice.addEntity(json, F("binary_sensor"), F("Connectivity"), false);

  //
  // Status entity
  //

  // prepare payload for Stove status sensor
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_status\","
                          "\"entity_category\":\"diagnostic\","
                          "\"name\":\"Status\","
                          "\"object_id\":\"stove_status\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("STAT"), F("STATUS"));
  setValueTemplate(F("STATUS"));

  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("STATUS"));

  //
  // Status Text entity
  //

  // prepare payload for Stove status text sensor
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_status_text\","
                          "\"device_class\":\"enum\","
                          "\"name\":\"Status\","
                          "\"object_id\":\"stove_status_text\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("STAT"), F("STATUS"));
  setTemplateField(F("value_template"), F("STATUS"), F("{% set ns = namespace(found=false) %}{% set statusList=[([0],'Off'),([1],'Off (Chrono)'),([2],'Test Fire'),([3],'Heat Up'),([4],'Fuel Ignition'),([5],'Ignition Test'),([6],'Burning'),([7],'Burning (Modulating)'),([8],'Burning (Flue Gas Limit)'),([9],'Eco Standby'),([10],'Fire Stop'),([11],'Clean Fire'),([12],'Cooling Down'),([17],'Keep Fire'),([239],'MFDoor Alarm'),([240],'Fire Error'),([241],'Chimney Alarm'),([243],'Grate Error'),([244],'NTC2 Alarm'),([245],'NTC3 Alarm'),([246],'TC2 Alarm'),([247],'Door Alarm'),([248],'Pressure Alarm'),([249],'NTC1 Alarm'),([250],'TC1 Alarm'),([252],'Gas Alarm'),([253],'No Pellet Alarm'),([254],'Config Alarm')] %}{% for num,text in statusList %}{% if int({v}) in num %}{{ text }}{% set ns.found = true %}{% break %}{% endif %}{% endfor %}{% if not ns.found %}Unknown STATUS code {{ {v} }}{% endif %}"));

  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("STATUS_Text"));

  //
  // Alarm entity
  //

  // prepare payload for Stove alarm binary sensor: STATUS codes from 239 are alarms
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"binary_sensor.stove_alarm\","
                          "\"device_class\":\"problem\","
                          "\"name\":\"Alarm\","
                          "\"object_id\":\"stove_alarm\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("STAT"), F("STATUS"));
  setTemplateField(F("value_template"), F("STATUS"), F("{{ iif(({v} | int(0)) >= 239, 'ON', 'OFF') }}"));

  // add to the stove device
  hassDevice.addEntity(json, F("binary_sensor"), F("Alarm"));

  //
  // Thermostat entity
  //

  // define probe number
  uint8_t probeNumber = staticData.MAINTPROBE;                                                           // default case covering AirType and other HydroType
  if (isHydroType && (staticData.UICONFIG == 1 || staticData.UICONFIG == 3 || staticData.UICONFIG == 4)) // for Hydro which are in a Config controlling Water temperature
    probeNumber = 0;                                                                                     // T1

  String probeField = String(F("T")) + (char)('1' + probeNumber);

  // prepare payload for Stove thermostat
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"climate.stove_thermostat\","
                          "\"mode_command_template\":\"CMD+{{ iif(value == 'off', 'OFF', 'ON') }}\","
                          "\"mode_command_topic\":\"~/cmd\","
                          "\"modes\":[\"off\",\"heat\"],"
                          "\"name\":\"Thermostat\","
                          "\"object_id\":\"stove_thermostat\","
                          "\"optimistic\":false,"
                          "\"payload_off\":\"CMD+OFF\","
                          "\"payload_on\":\"CMD+ON\","
                          "\"power_command_topic\":\"~/cmd\","
                          "\"temperature_command_topic\":\"~/cmd\","
                          "\"temperature_unit\":\"C\""
                          "}"));
  setTemplateField(F("action_template"), F("STATUS"), F("{% set intSTATUS = ({v} | int(0)) %}{{ iif((1 < intSTATUS < 9) or intSTATUS == 11, 'heating', iif(intSTATUS > 0, 'idle', 'off')) }}"));

  json[F("action_topic")] = getStateTopic(F("STAT"), F("STATUS"));

  // burner_status attribute for VTherm Pellet Stove (labels must match VTherm and stay consistent with mode/action)
  json[F("json_attributes_topic")] = getStateTopic(F("STAT"), F("STATUS"));
  setTemplateField(F("json_attributes_template"), F("STATUS"), F("{% set s = ({v} | int(-1)) %}{% set b = 'Off' if s == 0 else 'Flame On' if s in [6,7,8,11] else 'Eco idle' if s in [9,17] else 'Cooling down' if s in [10,12] else 'Unknown' %}{{ {'burner_status': b} | tojson }}"));

  if (_ha.mqtt.type == HaMqttType::GenericJson)
    json[F("current_temperature_template")] = String(F("{{ value_json.")) + probeField + F(" }}");
  json[F("current_temperature_topic")] = getStateTopic(F("TMPS"), probeField);

  if (hasRoomFan)
  {

    json[F("fan_mode_command_template")] = F("SET+RFAN+{{ {'off':0,'1':1,'2':2,'3':3,'4':4,'5':5,'high':6,'auto':7}[value] }}");
    json[F("fan_mode_command_topic")] = F("~/cmd");
    setTemplateField(F("fan_mode_state_template"), F("F2L"), F("{{ ['off',1,2,3,4,5,'high','auto'][int({v})] }}"));
    json[F("fan_mode_state_topic")] = getStateTopic(F("FAND"), F("F2L"));

    json[F("fan_modes")] = serialized((isAirType && hasFanAuto) ? F("[\"off\",\"1\",\"2\",\"3\",\"4\",\"5\",\"high\",\"auto\"]") : F("[\"off\",\"1\",\"2\",\"3\",\"4\",\"5\",\"high\"]"));
  }

  // Adjust max_temp for stove with air temperature setPoint, goal is to center the range around 19°C (Does someone really wants its room at 51°C ...)
  json[F("max_temp")] = (isHydroType && (staticData.UICONFIG == 1 || staticData.UICONFIG == 3 || staticData.UICONFIG == 4)) ? staticData.SPLMAX : staticData.SPLMIN + 2 * (19 - staticData.SPLMIN);
  json[F("min_temp")] = staticData.SPLMIN;

  if (hasFineSetPoint)
  {
    json[F("precision")] = 0.1;
    json[F("temp_step")] = 0.2;
    json[F("temperature_command_template")] = F("SET+STPF+{{ '%.1f' | format(value | float) }}");
  }
  else
    json[F("temperature_command_template")] = F("SET+SETP+{{ value|int }}");

  setTemplateField(F("mode_state_template"), F("STATUS"), F("{{ iif(({v} | int(0)) > 0, 'heat', 'off') }}"));

  json[F("mode_state_topic")] = getStateTopic(F("STAT"), F("STATUS"));
  // modes already in deserialized JSON

  if (_ha.mqtt.type == HaMqttType::GenericJson)
    json[F("temperature_state_template")] = F("{{ value_json.SETP }}");
  json[F("temperature_state_topic")] = getStateTopic(F("SETP"), F("SETP"));

  // add to the stove device
  hassDevice.addEntity(json, F("climate"), F("Thermostat"));

  //
  // Supply Water temperature entity
  //

  if (isHydroType)
  {
    // T1 probe config is fixed for hydro type stove

    // prepare payload for Stove supply water temperature sensor
    deserializeJson(json, F("{"
                            "\"default_entity_id\":\"sensor.stove_supplywatertemp\","
                            "\"device_class\":\"temperature\","
                            "\"name\":\"Supply Water Temperature\","
                            "\"object_id\":\"stove_supplywatertemp\","
                            "\"suggested_display_precision\":1,"
                            "\"state_class\":\"measurement\","
                            "\"unit_of_measurement\":\"°C\""
                            "}"));
    json[F("state_topic")] = getStateTopic(F("TMPS"), F("T1"));
    setValueTemplate(F("T1"));

    // add to the stove device
    hassDevice.addEntity(json, F("sensor"), F("SupplyWaterTemp"));
  }

  //
  // Room/Tank Water/Return Water temperature entity
  //

  // define probe number
  probeNumber = staticData.MAINTPROBE; // default case covering AirType and other HydroType
  if (isHydroType)
  {
    if (staticData.UICONFIG == 1)
      probeNumber = 1; // T2
    else if (staticData.UICONFIG == 10)
      probeNumber = 4; // T5
  }

  probeField = String(F("T")) + (char)('1' + probeNumber);

  // define sensor name
  const __FlashStringHelper *tempSensorNameList[] = {F("Room"), F("Return Water"), F("Tank Water")};
  const __FlashStringHelper *tempSensorUniqueIdSuffixList[] = {F("RoomTemp"), F("ReturnWaterTemp"), F("TankWaterTemp")};
  uint8_t tempSensorNameIndex = 0; // default case covering AirType
  if (isHydroType)
  {
    if (staticData.UICONFIG == 1)
      tempSensorNameIndex = 1; // Return Water
    else if (staticData.UICONFIG == 3 || staticData.UICONFIG == 4)
      tempSensorNameIndex = 2; // Tank Water
  }

  // prepare payload for Stove main temperature sensor
  deserializeJson(json, F("{"
                          "\"device_class\":\"temperature\","
                          "\"suggested_display_precision\":1,"
                          "\"state_class\":\"measurement\","
                          "\"unit_of_measurement\":\"°C\""
                          "}"));
  String defaultEntityIdSuffix = tempSensorNameList[tempSensorNameIndex];
  defaultEntityIdSuffix.replace(" ", "");
  defaultEntityIdSuffix.toLowerCase();
  json[F("default_entity_id")] = String(F("sensor.stove_")) + defaultEntityIdSuffix + F("temp");
  json[F("name")] = String(tempSensorNameList[tempSensorNameIndex]) + F(" Temperature");
  json[F("object_id")] = String(F("stove_")) + defaultEntityIdSuffix + F("temp");
  json[F("state_topic")] = getStateTopic(F("TMPS"), probeField);
  setValueTemplate(probeField);

  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), tempSensorUniqueIdSuffixList[tempSensorNameIndex]);

  //
  // Flue Gas temperature entity (T3)
  //

  // prepare payload for Stove flue gas temperature sensor
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_fluegastemp\","
                          "\"device_class\":\"temperature\","
                          "\"enabled_by_default\":false,"
                          "\"name\":\"Flue Gas Temperature\","
                          "\"object_id\":\"stove_fluegastemp\","
                          "\"suggested_display_precision\":1,"
                          "\"state_class\":\"measurement\","
                          "\"unit_of_measurement\":\"°C\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("TMPS"), F("T3"));
  setValueTemplate(F("T3"));

  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("FlueGasTemp"));

  //
  // Pellet consumption entity
  //

  // prepare payload for Stove pellet consumption sensor
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_pqt\","
                          "\"device_class\":\"weight\","
                          "\"icon\":\"mdi:chart-bell-curve-cumulative\","
                          "\"name\":\"Pellet Consumed\","
                          "\"object_id\":\"stove_pqt\","
                          "\"state_class\":\"total_increasing\","
                          "\"unit_of_measurement\":\"kg\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("CNTR"), F("PQT"));
  setValueTemplate(F("PQT"));

  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("PQT"));

  //
  // Service time counter entity
  //

  // prepare payload for Stove service time counter sensor
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_servicetimecounter\","
                          "\"icon\":\"mdi:account-wrench-outline\","
                          "\"name\":\"Service Time Counter\","
                          "\"object_id\":\"stove_servicetimecounter\","
                          "\"state_class\":\"total_increasing\","
                          "\"unit_of_measurement\":\"h\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("CNTR"), F("SERVICETIME"));
  setTemplateField(F("value_template"), F("SERVICETIME"), F("{{ {v}.split(':')[0] }}"));

  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("ServiceTimeCounter"));

  //
  // Feeder entity
  //

  // prepare payload for Stove feeder sensor: feeder (auger) ON time of each feed cycle, in seconds (stove counts it in 0.1 s steps)
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_feeder\","
                          "\"device_class\":\"duration\","
                          "\"enabled_by_default\":false,"
                          "\"entity_category\":\"diagnostic\","
                          "\"name\":\"Feeder\","
                          "\"object_id\":\"stove_feeder\","
                          "\"state_class\":\"measurement\","
                          "\"unit_of_measurement\":\"s\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("POWR"), F("FDR"));
  setValueTemplate(F("FDR"));

  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("Feeder"));

  //
  // Target Differential Pressure entity
  //

  // prepare payload for Stove target differential pressure sensor
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_targetdifferentialpressure\","
                          "\"device_class\":\"pressure\","
                          "\"enabled_by_default\":false,"
                          "\"entity_category\":\"diagnostic\","
                          "\"name\":\"Target Differential Pressure\","
                          "\"object_id\":\"stove_targetdifferentialpressure\","
                          "\"state_class\":\"measurement\","
                          "\"unit_of_measurement\":\"mPa\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("DPRS"), F("DP_TARGET"));
  setTemplateField(F("value_template"), F("DP_TARGET"), F("{{ (int({v}) * 1000 / 60) | round }}"));

  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("TargetDifferentialPressure"));

  //
  // Differential Pressure entity
  //

  // prepare payload for Stove differential pressure sensor
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_differentialpressure\","
                          "\"device_class\":\"pressure\","
                          "\"enabled_by_default\":false,"
                          "\"entity_category\":\"diagnostic\","
                          "\"name\":\"Differential Pressure\","
                          "\"object_id\":\"stove_differentialpressure\","
                          "\"state_class\":\"measurement\","
                          "\"unit_of_measurement\":\"mPa\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("DPRS"), F("DP_PRESS"));
  setTemplateField(F("value_template"), F("DP_PRESS"), F("{{ (int({v}) * 1000 / 60) | round }}"));

  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("DifferentialPressure"));

  //
  // OnOff entity
  //

  if (hasOnOff)
  {

    // prepare payload for Stove onoff switch
    deserializeJson(json, F("{"
                            "\"command_topic\":\"~/cmd\","
                            "\"default_entity_id\":\"switch.stove_on_off\","
                            "\"icon\":\"mdi:power\","
                            "\"name\":\"On/Off\","
                            "\"object_id\":\"stove_on_off\","
                            "\"payload_off\":\"CMD+OFF\","
                            "\"payload_on\":\"CMD+ON\","
                            "\"state_off\":\"OFF\","
                            "\"state_on\":\"ON\""
                            "}"));
    json[F("state_topic")] = getStateTopic(F("STAT"), F("STATUS"));
    setTemplateField(F("value_template"), F("STATUS"), F("{{ iif(({v} | int(0)) > 1 and ({v} | int(0)) != 10, 'ON', 'OFF') }}"));

    // add to the stove device
    hassDevice.addEntity(json, F("switch"), F("ON_OFF"));
  }

  //
  // SetPoint entity
  //

  if (hasSetPoint)
  {

    // prepare payload for Stove setpoint number
    deserializeJson(json, F("{"
                            "\"command_topic\":\"~/cmd\","
                            "\"default_entity_id\":\"number.stove_setp\","
                            "\"device_class\":\"temperature\","
                            "\"mode\":\"slider\","
                            "\"name\":\"SetPoint\","
                            "\"object_id\":\"stove_setp\","
                            "\"unit_of_measurement\":\"°C\""
                            "}"));
    json[F("min")] = staticData.SPLMIN;
    json[F("max")] = staticData.SPLMAX;
    if (hasFineSetPoint)
    {
      json[F("step")] = 0.2;
      json[F("command_template")] = F("SET+STPF+{{ '%.1f' | format(value | float) }}");
    }
    else
      json[F("command_template")] = F("SET+SETP+{{ value|int }}");
    json[F("state_topic")] = getStateTopic(F("SETP"), F("SETP"));
    setValueTemplate(F("SETP"));

    // add to the stove device
    hassDevice.addEntity(json, F("number"), F("SETP"));
  }

  //
  // Power entity
  //

  if (hasPower)
  {

    // prepare payload for Stove power number
    deserializeJson(json, F("{"
                            "\"command_template\":\"SET+POWR+{{ value }}\","
                            "\"command_topic\":\"~/cmd\","
                            "\"default_entity_id\":\"number.stove_pwr\","
                            "\"icon\":\"mdi:signal\","
                            "\"min\":1,"
                            "\"max\":5,"
                            "\"mode\":\"slider\","
                            "\"name\":\"Power\","
                            "\"object_id\":\"stove_pwr\""
                            "}"));
    json[F("state_topic")] = getStateTopic(F("POWR"), F("PWR"));
    setValueTemplate(F("PWR"));

    // add to the stove device
    hassDevice.addEntity(json, F("number"), F("PWR"));
  }

  //
  // RoomFan entity
  //

  if (hasRoomFan)
  {

    // prepare payload for Stove room fan
    deserializeJson(json, F("{"
                            "\"availability_mode\":\"all\","
                            "\"command_template\":\"SET+RFAN+{{ value }}\","
                            "\"command_topic\":\"~/cmd\","
                            "\"default_entity_id\":\"number.stove_rfan\","
                            "\"icon\":\"mdi:fan\","
                            "\"min\":0,"
                            "\"max\":6,"
                            "\"name\":\"Room Fan\","
                            "\"object_id\":\"stove_rfan\","
                            "\"payload_reset\":\"7\""
                            "}"));
    // specific availibility for room fan
    JsonArray availability = json["availability"].to<JsonArray>();

    JsonObject availability_0 = availability.add<JsonObject>();
    availability_0["topic"] = F("~/connected");
    availability_0["value_template"] = F("{{ iif((value | int(0)) > 1, 'online', 'offline') }}");

    JsonObject availability_1 = availability.add<JsonObject>();
    availability_1["topic"] = getStateTopic(F("FAND"), F("F2L"));
    if (_ha.mqtt.type == HaMqttType::Generic || _ha.mqtt.type == HaMqttType::GenericCategorized)
      availability_1["value_template"] = F("{{ iif((value | int(7)) < 7, 'online', 'offline') }}");
    else if (_ha.mqtt.type == HaMqttType::GenericJson)
      availability_1["value_template"] = F("{{ iif((value_json.F2L | int(7)) < 7, 'online', 'offline') }}");

    json[F("state_topic")] = getStateTopic(F("FAND"), F("F2L"));
    setValueTemplate(F("F2L"));

    // add to the stove device
    hassDevice.addEntity(json, F("number"), F("RFAN"), false);
  }

  //
  // RoomFan Auto entity
  //

  if (isAirType && hasFanAuto)
  {

    // prepare payload for Stove room fan auto mode
    deserializeJson(json, F("{"
                            "\"command_topic\":\"~/cmd\","
                            "\"default_entity_id\":\"switch.stove_rfan_auto\","
                            "\"icon\":\"mdi:fan-auto\","
                            "\"name\":\"Room Fan Auto\","
                            "\"object_id\":\"stove_rfan_auto\","
                            "\"payload_off\":\"SET+RFAN+3\","
                            "\"payload_on\":\"SET+RFAN+7\","
                            "\"state_off\":\"OFF\","
                            "\"state_on\":\"ON\""
                            "}"));
    json[F("state_topic")] = getStateTopic(F("FAND"), F("F2L"));
    setTemplateField(F("value_template"), F("F2L"), F("{{ iif(({v} | int(0)) == 7, 'ON', 'OFF') }}"));

    // add to the stove device
    hassDevice.addEntity(json, F("switch"), F("RFAN_Auto"));
  }

  //
  // Fan3 entity
  //

  if (hasFan3)
  {

    // entity type depends on Min and Max value of FAN3
    // prepare payload for Stove fan3 number
    deserializeJson(json, F("{"
                            "\"command_topic\":\"~/cmd\","
                            "\"icon\":\"mdi:fan-speed-2\","
                            "\"name\":\"Left Fan\","
                            "\"object_id\":\"stove_fan3\""
                            "}"));
    json[F("state_topic")] = getStateTopic(F("FAND"), F("F3L"));
    setValueTemplate(F("F3L"));

    // add entity type specific configuration
    if (ifFan3SwitchEntity)
    {
      json[F("default_entity_id")] = F("switch.stove_fan3");
      json[F("payload_off")] = F("SET+FN3L+0");
      json[F("payload_on")] = F("SET+FN3L+1");
      json[F("state_off")] = "0";
      json[F("state_on")] = "1";
    }
    else
    {
      json[F("default_entity_id")] = F("number.stove_fan3");
      json[F("command_template")] = F("SET+FN3L+{{ value }}");
      json[F("min")] = allStatusData.FANLMINMAX[2];
      json[F("max")] = allStatusData.FANLMINMAX[3];
      json[F("mode")] = F("slider");
    }

    // add to the stove device
    hassDevice.addEntity(json, ifFan3SwitchEntity ? F("switch") : F("number"), F("FAN3"));
  }

  //
  // Fan4 entity
  //

  if (hasFan4)
  {

    // entity type depends on Min and Max value of FAN4
    // prepare payload for Stove fan4 number
    deserializeJson(json, F("{"
                            "\"command_topic\":\"~/cmd\","
                            "\"icon\":\"mdi:fan-speed-3\","
                            "\"name\":\"Right Fan\","
                            "\"object_id\":\"stove_fan4\""
                            "}"));
    json[F("state_topic")] = getStateTopic(F("FAND"), F("F4L"));
    setValueTemplate(F("F4L"));

    // add entity type specific configuration
    if (ifFan4SwitchEntity)
    {
      json[F("default_entity_id")] = F("switch.stove_fan4");
      json[F("payload_off")] = F("SET+FN4L+0");
      json[F("payload_on")] = F("SET+FN4L+1");
      json[F("state_off")] = "0";
      json[F("state_on")] = "1";
    }
    else
    {
      json[F("default_entity_id")] = F("number.stove_fan4");
      json[F("command_template")] = F("SET+FN4L+{{ value }}");
      json[F("min")] = allStatusData.FANLMINMAX[4];
      json[F("max")] = allStatusData.FANLMINMAX[5];
      json[F("mode")] = F("slider");
    }

    // add to the stove device
    hassDevice.addEntity(json, ifFan4SwitchEntity ? F("switch") : F("number"), F("FAN4"));
  }

  //
  // Set Time entity
  //

  // prepare payload for Stove set time button
  deserializeJson(json, F("{"
                          "\"command_template\":\"SET+TIME+{{ now().strftime('%Y-%m-%d+%H:%M:%S') }}\","
                          "\"command_topic\":\"~/cmd\","
                          "\"default_entity_id\":\"button.stove_set_time\","
                          "\"entity_category\":\"diagnostic\","
                          "\"icon\":\"mdi:clock-outline\","
                          "\"name\":\"Set Time\","
                          "\"object_id\":\"stove_set_time\""
                          "}"));
  // add to the stove device
  hassDevice.addEntity(json, F("button"), F("SET_TIME"));

  //
  // Chrono entities (see mqttPublishWpcl)
  //

  // prepare payload for the Current program sensor: program of the slot in progress, "Between slots", "Paused", "Chrono off" or
  // "Stove chrono"
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_current_program\","
                          "\"icon\":\"mdi:calendar-clock\","
                          "\"name\":\"Current program\","
                          "\"object_id\":\"stove_current_program\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("WPCL"), F("CHRONO_PROGRAM"));
  setValueTemplate(F("CHRONO_PROGRAM"));
  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("CurrentProgram"));

  // prepare payload for the Chrono switch: chrono in use (stove or WPalaControl) on or off
  deserializeJson(json, F("{"
                          "\"command_topic\":\"~/cmd\","
                          "\"default_entity_id\":\"switch.stove_chrono\","
                          "\"icon\":\"mdi:calendar-clock\","
                          "\"name\":\"Chrono\","
                          "\"object_id\":\"stove_chrono\","
                          "\"payload_off\":\"SET+CHRO+0\","
                          "\"payload_on\":\"SET+CHRO+1\","
                          "\"state_off\":\"0\","
                          "\"state_on\":\"1\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("WPCL"), F("CHRONO_ENABLED"));
  setValueTemplate(F("CHRONO_ENABLED"));
  // add to the stove device
  hassDevice.addEntity(json, F("switch"), F("CHRONO"));

  //
  // Timer entities (see mqttPublishWpcl), for stoves with on / off
  //

  if (!hasOnOff)
    return;

  // prepare payload for the Timer sensor: "On at 12:30", "Off at 06:30 tomorrow", "No timer"
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_timer\","
                          "\"icon\":\"mdi:timer-outline\","
                          "\"name\":\"Timer\","
                          "\"object_id\":\"stove_timer\""
                          "}"));
  json[F("state_topic")] = getStateTopic(F("WPCL"), F("TIMER"));
  setValueTemplate(F("TIMER"));
  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("TIMER"));

  // prepare payload for the Set timer select: "No timer" cancels, "On in 1 h"... starts a Timer (minutes from the option text);
  // "Other": a Timer set on the Overview with another delay (sends nothing)
  deserializeJson(json, F("{"
                          "\"command_template\":\"{% if value == 'No timer' %}SET+TIMC{% elif value != 'Other' %}{% set p = value.split(' ') %}"
                          "SET+TIMR+{{ 1 if p[0] == 'On' else 0 }}+{{ (p[2] | int) * (60 if p[3] == 'h' else 1) }}{% endif %}\","
                          "\"command_topic\":\"~/cmd\","
                          "\"default_entity_id\":\"select.stove_set_timer\","
                          "\"icon\":\"mdi:timer-edit-outline\","
                          "\"name\":\"Set timer\","
                          "\"object_id\":\"stove_set_timer\","
                          "\"options\":[\"No timer\",\"On in 30 min\",\"On in 1 h\",\"On in 2 h\",\"On in 4 h\",\"On in 8 h\","
                          "\"Off in 30 min\",\"Off in 1 h\",\"Off in 2 h\",\"Off in 4 h\",\"Off in 8 h\",\"Other\"]"
                          "}"));
  json[F("state_topic")] = getStateTopic(F("WPCL"), F("TIMER_SET"));
  setValueTemplate(F("TIMER_SET"));
  // add to the stove device
  hassDevice.addEntity(json, F("select"), F("TIMER_SET"));
}

bool WPalaControl::executePalaCmd(const String &cmd, JsonDocument &jsonDoc, bool publish /* = false*/)
{
  bool cmdProcessed = false;                                               // cmd has been processed
  Palazzetti::CommandResult cmdSuccess = Palazzetti::CommandResult::ERROR; // result of the command: ERROR until a stove call sets it (an invalid command is never sent)

  // Prepare answer structure --------------------------------------------------
  jsonDoc.clear();
  JsonObject info = jsonDoc["INFO"].to<JsonObject>();
  JsonObject data = jsonDoc["DATA"].to<JsonObject>();
  const __FlashStringHelper *palaCategory = F(""); // used to return data to the correct MQTT category (if needed)

  // Parse parameters ----------------------------------------------------------
  uint8_t cmdParamNumber = 0;
  uint16_t cmdParams[6] = {};
  char paramBuf[40] = {};

  // if cmd length means there is parameters
  // (except for SET LABL, which takes free text)
  if (cmd.length() > 9 && cmd[8] == ' ' && !cmd.startsWith(F("SET LABL ")))
  {
    // check parameters length before copying to a temporary buffer
    const char *rawParams = cmd.c_str() + 9;
    if (strlen(rawParams) >= sizeof(paramBuf))
    {
      cmdProcessed = true;
      info["MSG"] = F("Parameters too long");
    }

    if (!cmdProcessed)
    {
      // copy parameters to a temporary buffer for parsing
      strlcpy(paramBuf, rawParams, sizeof(paramBuf));

      // trim leading spaces
      char *start = paramBuf;
      while (*start == ' ')
        start++;
      if (start != paramBuf)
        memmove(paramBuf, start, strlen(start) + 1);

      // trim trailing spaces
      int len = strlen(paramBuf);
      while (len > 0 && paramBuf[len - 1] == ' ')
        paramBuf[--len] = '\0';

      // special case SET TIME: replace '-' and ':' with ' '
      if (cmd.startsWith(F("SET TIME ")))
      {
        for (char *q = paramBuf; *q; q++)
          if (*q == '-' || *q == ':')
            *q = ' ';
      }

      // special case SET STPF: replace '.' with ' '
      if (cmd.startsWith(F("SET STPF ")))
      {
        for (char *q = paramBuf; *q; q++)
          if (*q == '.')
            *q = ' ';
      }

      // collapse consecutive spaces into one
      char *r = paramBuf, *w = paramBuf;
      while (*r)
      {
        *w++ = *r++;
        if (r[-1] == ' ')
          while (*r == ' ')
            r++;
      }
      *w = '\0';

      // split parameters by space and convert to integer
      char *tok = strtok(paramBuf, " ");
      while (tok && cmdParamNumber < 6)
      {
        char *endPtr = nullptr;
        long parsedValue = strtol(tok, &endPtr, 10);

        // special case SET STPF (second parameter is the decimal part) (handle 19.8 instead of 19.80)
        if (cmdParamNumber == 1 && cmd.startsWith(F("SET STPF ")) && strlen(tok) == 1)
          parsedValue *= 10;

        // special case EXT ADRD and EXT ADWR (first parameter is an hexadecimal address)
        if (cmdParamNumber == 0 && (cmd.startsWith(F("EXT ADRD ")) || cmd.startsWith(F("EXT ADWR "))))
          parsedValue = strtol(tok, &endPtr, 16);

        // Conversion is valid only if the full token is numeric and the value fits uint16_t.
        if (endPtr != tok && *endPtr == '\0' && parsedValue >= 0 && parsedValue <= 0xFFFF)
          cmdParams[cmdParamNumber] = parsedValue;
        else
        {
          cmdProcessed = true;
          info["MSG"] = (String(F("Incorrect Parameter Value : ")) + tok).c_str();
          break;
        }

        cmdParamNumber++;
        tok = strtok(NULL, " ");
      }

      // too much parameters has been sent
      if (!cmdProcessed && tok)
      {
        cmdProcessed = true;
        info["MSG"] = F("Incorrect Parameter Number");
      }
    }
  }

  // Dispatch command ---------------------------------------------------------

  if (!cmdProcessed)
  {
    if (cmd.startsWith(F("CMD ")))
      cmdSuccess = executePalaCmdCmd(cmd, data, info, palaCategory, cmdProcessed);
    else if (cmd.startsWith(F("GET ")))
      cmdSuccess = executePalaCmdGet(cmd, data, info, palaCategory, cmdProcessed, cmdParamNumber, cmdParams);
    else if (cmd.startsWith(F("SET ")))
      cmdSuccess = executePalaCmdSet(cmd, data, info, palaCategory, cmdProcessed, cmdParamNumber, cmdParams);
    else if (cmd.startsWith(F("EXT ")))
      cmdSuccess = executePalaCmdExt(cmd, data, info, palaCategory, cmdProcessed, cmdParamNumber, cmdParams);
  }

  // Process result -----------------------------------------------------------

  // if command has been processed
  if (cmdProcessed)
  {
    // if MQTT protocol is enabled then update connected topic to reflect stove connectivity
    // (not for the Timer commands and SET CHRO with the WPalaControl chrono: nothing is sent to the stove)
    bool stoveCmd = !cmd.startsWith(F("SET TIMR")) && cmd != F("SET TIMC") &&
                    !(cmd.startsWith(F("SET CHRO ")) && _chronoSource == ChronoSource::WPalaControl);
    if (_ha.protocol == HaProtocol::Mqtt && stoveCmd)
      mqttPublishStoveConnected(cmdSuccess);

    // if communication with stove was successful
    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      info["CMD"] = cmd.substring(0, 8);

      info["RSP"] = F("OK");
      jsonDoc["SUCCESS"] = true;

      if (publish && strlen_P((PGM_P)palaCategory) > 0)
      {
        _sse.broadcast(jsonDoc);

        // always publish (publishTick session, MQTT command, stove clock sync), failures are kept for the session result
        if (_ha.protocol == HaProtocol::Mqtt && !mqttPublishData(palaCategory, jsonDoc))
          _haSendFailed = true;
      }
    }
    else
    {
      info["CMD"] = cmd;

      // the stove did not answer
      if (cmdSuccess == Palazzetti::CommandResult::COMMUNICATION_ERROR)
      {
        info["RSP"] = F("TIMEOUT");
        info["MSG"] = F("Stove communication failed");
      }
      // invalid parameters (MSG already set), or command rejected by the library or refused by the stove
      else
      {
        info["RSP"] = F("ERROR");
        if (info["MSG"].isNull())
          info["MSG"] = F("Command rejected (invalid value or refused by the stove)");
      }

      jsonDoc["SUCCESS"] = false;
      data["NODATA"] = true;
    }
  }
  else
  {
    // command is unknown and not processed
    info["RSP"] = F("ERROR");
    info["CMD"] = F("UNKNOWN");
    info["MSG"] = F("No valid request received");
    jsonDoc["SUCCESS"] = false;
    data["NODATA"] = true;
  }

  return jsonDoc["SUCCESS"].as<bool>();
}

Palazzetti::CommandResult WPalaControl::executePalaCmdCmd(const String &cmd, JsonObject &data, JsonObject &info, const __FlashStringHelper *&palaCategory, bool &cmdProcessed)
{
  Palazzetti::CommandResult cmdSuccess = Palazzetti::CommandResult::ERROR; // until a stove call sets it

  if (cmd == F("CMD OFF"))
  {
    cmdProcessed = true;
    palaCategory = F("STAT");

    Palazzetti::StatusData statusData;
    cmdSuccess = _Pala.switchOff(&statusData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      // switched off by a user (Overview, Home Assistant, API), not by the chrono or the Timer: a Timer switching the stove off
      // is cancelled (done), one switching it the other way is kept; a switch of the chrono or the Timer still being tried
      // again is dropped (it would undo this one)
      if (!_chronoSwitching)
      {
        if (_timerAction == ChronoSwitch::Off)
          timerCancel();
        _chronoSwitchPending = ChronoSwitch::None;
      }
      data["STATUS"] = statusData.STATUS;
      data["LSTATUS"] = statusData.LSTATUS;
      data["FSTATUS"] = statusData.FSTATUS;
    }
  }
  else if (cmd == F("CMD ON"))
  {
    cmdProcessed = true;
    palaCategory = F("STAT");

    Palazzetti::StatusData statusData;
    cmdSuccess = _Pala.switchOn(&statusData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      // switched on by a user (Overview, Home Assistant, API), not by the chrono or the Timer: a Timer switching the stove on
      // is cancelled (done), one switching it the other way is kept; a switch of the chrono or the Timer still being tried
      // again is dropped (it would undo this one)
      if (!_chronoSwitching)
      {
        if (_timerAction == ChronoSwitch::On)
          timerCancel();
        _chronoSwitchPending = ChronoSwitch::None;
      }
      data["STATUS"] = statusData.STATUS;
      data["LSTATUS"] = statusData.LSTATUS;
      data["FSTATUS"] = statusData.FSTATUS;
    }
  }

  return cmdSuccess;
}

Palazzetti::CommandResult WPalaControl::executePalaCmdGet(const String &cmd, JsonObject &data, JsonObject &info, const __FlashStringHelper *&palaCategory, bool &cmdProcessed, uint8_t cmdParamNumber, const uint16_t *cmdParams)
{
  Palazzetti::CommandResult cmdSuccess = Palazzetti::CommandResult::ERROR; // until a stove call sets it

  auto addFloat = [](JsonObject &obj, const char *key, float val)
  {
    char buf[10];
    dtostrf(val, 1, 2, buf);
    obj[key] = serialized(buf);
  };

  if (cmd == F("GET ALLS"))
  {
    cmdProcessed = true;
    palaCategory = F("ALLS");

    bool refreshStatus = false;
    unsigned long currentMillis = millis();
    if ((currentMillis - _lastAllStatusRefreshMillis) > 15000UL) // refresh AllStatus data if it's 15sec old
      refreshStatus = true;

    Palazzetti::AllStatusData allStatusData;
    cmdSuccess = _Pala.getAllStatus(refreshStatus, allStatusData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      if (refreshStatus)
        _lastAllStatusRefreshMillis = currentMillis;

      data["MBTYPE"] = allStatusData.MBTYPE;
      data["MAC"] = WifiMan::getMacAddress();
      data["MOD"] = allStatusData.MOD;
      data["VER"] = allStatusData.VER;
      data["CORE"] = allStatusData.CORE;
      data["FWDATE"] = allStatusData.FWDATE;
      data["APLTS"] = allStatusData.APLTS;
      data["APLWDAY"] = allStatusData.APLWDAY;
      data["CHRSTATUS"] = allStatusData.CHRSTATUS;
      data["STATUS"] = allStatusData.STATUS;
      data["LSTATUS"] = allStatusData.LSTATUS;
      data["FSTATUS"] = allStatusData.FSTATUS;
      if (allStatusData.isMFSTATUSValid)
        data["MFSTATUS"] = allStatusData.MFSTATUS;
      addFloat(data, "SETP", allStatusData.SETP);
      addFloat(data, "SECO", allStatusData.SECO);
      data["BECO"] = allStatusData.BECO;
      data["PUMP"] = allStatusData.PUMP;
      data["PQT"] = allStatusData.PQT;
      data["F1V"] = allStatusData.F1V;
      data["F1RPM"] = allStatusData.F1RPM;
      data["F2L"] = allStatusData.F2L;
      data["F2LF"] = allStatusData.F2LF;
      JsonArray fanlminmax = data["FANLMINMAX"].to<JsonArray>();
      fanlminmax.add(allStatusData.FANLMINMAX[0]);
      fanlminmax.add(allStatusData.FANLMINMAX[1]);
      fanlminmax.add(allStatusData.FANLMINMAX[2]);
      fanlminmax.add(allStatusData.FANLMINMAX[3]);
      fanlminmax.add(allStatusData.FANLMINMAX[4]);
      fanlminmax.add(allStatusData.FANLMINMAX[5]);
      data["F2V"] = allStatusData.F2V;
      if (allStatusData.isF3LF4LValid)
      {
        data["F3L"] = allStatusData.F3L;
        data["F4L"] = allStatusData.F4L;
      }
      data["PWR"] = allStatusData.PWR;
      addFloat(data, "FDR", allStatusData.FDR);
      data["DPT"] = allStatusData.DPT;
      data["DP"] = allStatusData.DP;
      data["IN"] = allStatusData.IN;
      if (allStatusData.isPLEVELValid)
        data["PLEVEL"] = allStatusData.PLEVEL;
      if (allStatusData.isPSENSCSTALEMPValid)
      {
        data["PSENSCSTA"] = allStatusData.PSENSCSTA;
        data["PSENSLEMP"] = allStatusData.PSENSLEMP;
      }
      data["OUT"] = allStatusData.OUT;
      addFloat(data, "T1", allStatusData.T1);
      addFloat(data, "T2", allStatusData.T2);
      addFloat(data, "T3", allStatusData.T3);
      addFloat(data, "T4", allStatusData.T4);
      addFloat(data, "T5", allStatusData.T5);

      data["EFLAGS"] = allStatusData.EFLAGS;
      if (allStatusData.isSNValid)
        data["SN"] = allStatusData.SN;
    }
  }
  else if (cmd == F("GET CHRD"))
  {
    cmdProcessed = true;
    palaCategory = F("CHRD");

    Palazzetti::ChronoData chronoData;
    cmdSuccess = _Pala.getChronoData(chronoData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["CHRSTATUS"] = chronoData.CHRSTATUS;

      // Add Programs (P1->P6)
      char programName[3] = {'P', 'X', 0};
      char time[6] = {'0', '0', ':', '0', '0', 0};
      for (uint8_t i = 0; i < 6; i++)
      {
        programName[1] = i + '1';
        JsonObject px = data[programName].to<JsonObject>();
        addFloat(px, "CHRSETP", chronoData.PCHRSETP[i]);
        time[0] = chronoData.PSTART[i][0] / 10 + '0';
        time[1] = chronoData.PSTART[i][0] % 10 + '0';
        time[3] = chronoData.PSTART[i][1] / 10 + '0';
        time[4] = chronoData.PSTART[i][1] % 10 + '0';
        px["START"] = time;
        time[0] = chronoData.PSTOP[i][0] / 10 + '0';
        time[1] = chronoData.PSTOP[i][0] % 10 + '0';
        time[3] = chronoData.PSTOP[i][1] / 10 + '0';
        time[4] = chronoData.PSTOP[i][1] % 10 + '0';
        px["STOP"] = time;
      }

      // Add Days (D1->D7)
      char dayName[3] = {'D', 'X', 0};
      char memoryName[3] = {'M', 'X', 0};
      for (uint8_t dayNumber = 0; dayNumber < 7; dayNumber++)
      {
        dayName[1] = dayNumber + '1';
        JsonObject dx = data[dayName].to<JsonObject>();
        for (uint8_t memoryNumber = 0; memoryNumber < 3; memoryNumber++)
        {
          memoryName[1] = memoryNumber + '1';
          if (chronoData.DM[dayNumber][memoryNumber])
          {
            programName[1] = chronoData.DM[dayNumber][memoryNumber] + '0';
            dx[memoryName] = programName;
          }
          else
            dx[memoryName] = F("OFF");
        }
      }
    }
  }
  else if (cmd == F("GET CNTR") || cmd == F("GET CUNT"))
  {
    cmdProcessed = true;
    palaCategory = F("CNTR");

    Palazzetti::CountersData countersData;
    cmdSuccess = _Pala.getCounters(countersData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["IGN"] = countersData.IGN;
      data["POWERTIME"] = countersData.POWERTIME;
      data["HEATTIME"] = countersData.HEATTIME;
      data["SERVICETIME"] = countersData.SERVICETIME;
      data["ONTIME"] = countersData.ONTIME;
      data["OVERTMPERRORS"] = countersData.OVERTMPERRORS;
      data["IGNERRORS"] = countersData.IGNERRORS;
      data["PQT"] = countersData.PQT;
    }
  }
  else if (cmd == F("GET DPRS"))
  {
    cmdProcessed = true;
    palaCategory = F("DPRS");

    Palazzetti::DPressData dpressData;
    cmdSuccess = _Pala.getDPressData(dpressData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["DP_TARGET"] = dpressData.DP_TARGET;
      data["DP_PRESS"] = dpressData.DP_PRESS;
    }
  }
  else if (cmd == F("GET FAND"))
  {
    cmdProcessed = true;
    palaCategory = F("FAND");

    Palazzetti::FanData fanData;
    cmdSuccess = _Pala.getFanData(fanData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["F1V"] = fanData.F1V;
      data["F2V"] = fanData.F2V;
      data["F1RPM"] = fanData.F1RPM;
      data["F2L"] = fanData.F2L;
      data["F2LF"] = fanData.F2LF;
      if (fanData.isF3SF4SValid)
      {
        addFloat(data, "F3S", fanData.F3S);
        addFloat(data, "F4S", fanData.F4S);
      }
      if (fanData.isF3LF4LValid)
      {
        data["F3L"] = fanData.F3L;
        data["F4L"] = fanData.F4L;
      }
    }
  }
  else if (cmd.startsWith(F("GET HPAR ")))
  {
    cmdProcessed = true;
    palaCategory = F("HPAR");

    if (cmdParamNumber != 1)
      info["MSG"] = String(F("Incorrect Parameter Number : ")) + cmdParamNumber;
    else if (cmdParams[0] > 0xFF) // hidden parameter number is uint8_t
      info["MSG"] = String(F("Incorrect Parameter Value : ")) + cmdParams[0];

    if (info["MSG"].isNull())
    {
      uint16_t hiddenParamValue;
      cmdSuccess = _Pala.getHiddenParameter(cmdParams[0], &hiddenParamValue);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        String hiddenParamName("HPAR");
        hiddenParamName += cmdParams[0];
        data[hiddenParamName] = hiddenParamValue;
      }
    }
  }
  else if (cmd == F("GET IOPT"))
  {
    cmdProcessed = true;
    palaCategory = F("IOPT");

    Palazzetti::IOData ioData;
    cmdSuccess = _Pala.getIO(ioData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["IN_I01"] = ioData.IN_I01;
      data["IN_I02"] = ioData.IN_I02;
      data["IN_I03"] = ioData.IN_I03;
      data["IN_I04"] = ioData.IN_I04;
      data["OUT_O01"] = ioData.OUT_O01;
      data["OUT_O02"] = ioData.OUT_O02;
      data["OUT_O03"] = ioData.OUT_O03;
      data["OUT_O04"] = ioData.OUT_O04;
      data["OUT_O05"] = ioData.OUT_O05;
      data["OUT_O06"] = ioData.OUT_O06;
      data["OUT_O07"] = ioData.OUT_O07;
    }
  }
  else if (cmd == F("GET LABL"))
  {
    cmdProcessed = true;
    palaCategory = F("LABL");
    cmdSuccess = Palazzetti::CommandResult::OK;

    data["LABEL"] = WiFi.getHostname();
  }
  else if (cmd == F("GET MDVE"))
  {
    cmdProcessed = true;
    palaCategory = F("MDVE");

    Palazzetti::ModelVersionData modelVersionData;
    cmdSuccess = _Pala.getModelVersion(modelVersionData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["MOD"] = modelVersionData.MOD;
      data["VER"] = modelVersionData.VER;
      data["CORE"] = modelVersionData.CORE;
      data["FWDATE"] = modelVersionData.FWDATE;
    }
  }
  else if (cmd.startsWith(F("GET PARM ")))
  {
    cmdProcessed = true;
    palaCategory = F("PARM");

    if (cmdParamNumber != 1)
      info["MSG"] = String(F("Incorrect Parameter Number : ")) + cmdParamNumber;
    else if (cmdParams[0] > 0xFF) // parameter number is uint8_t
      info["MSG"] = String(F("Incorrect Parameter Value : ")) + cmdParams[0];

    if (info["MSG"].isNull())
    {
      uint8_t paramValue;
      cmdSuccess = _Pala.getParameter(cmdParams[0], &paramValue);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        String paramName("PAR");
        paramName += cmdParams[0];
        data[paramName] = paramValue;
      }
    }
  }
  else if (cmd == F("GET SETP"))
  {
    cmdProcessed = true;
    palaCategory = F("SETP");

    Palazzetti::SetPointData setPointData;
    cmdSuccess = _Pala.getSetPoint(setPointData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      addFloat(data, "SETP", setPointData.SETP);
      addFloat(data, "SECO", setPointData.SECO);
      data["BECO"] = setPointData.BECO;
    }
  }
  else if (cmd == F("GET STAT"))
  {
    cmdProcessed = true;
    palaCategory = F("STAT");

    Palazzetti::StatusData statusData;
    cmdSuccess = _Pala.getStatus(statusData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["STATUS"] = statusData.STATUS;
      data["LSTATUS"] = statusData.LSTATUS;
      data["FSTATUS"] = statusData.FSTATUS;
    }
  }
  else if (cmd == F("GET STDT"))
  {
    cmdProcessed = true;
    palaCategory = F("STDT");

    Palazzetti::StaticData staticData;
    cmdSuccess = _Pala.getStaticData(staticData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      // ----- WPalaControl generated values -----
      data["LABEL"] = WiFi.getHostname();

      // Network infos
      data["GWDEVICE"] = F("wlan0"); // always wifi
      data["MAC"] = WifiMan::getMacAddress();
      data["GATEWAY"] = WifiMan::ipToCString(WiFi.gatewayIP());
      data["DNS"][0] = WifiMan::ipToCString(WiFi.dnsIP());

      // Wifi infos
      data["WMAC"] = WifiMan::getMacAddress();
      data["WMODE"] = (WiFi.getMode() & WIFI_STA) ? F("sta") : F("ap");
      data["WADR"] = (WiFi.getMode() & WIFI_STA) ? WifiMan::ipToCString(WiFi.localIP()) : WifiMan::ipToCString(WiFi.softAPIP());
      data["WGW"] = WifiMan::ipToCString(WiFi.gatewayIP());
      data["WENC"] = F("psk2");
      data["WPWR"] = String(WiFi.RSSI()) + F(" dBm");
      data["WSSID"] = WiFi.SSID();
      data["WPR"] = F("dhcp"); // always reported as dhcp
      data["WMSK"] = WifiMan::ipToCString(WiFi.subnetMask());
      data["WBCST"] = WifiMan::ipToCString(WiFi.broadcastIP());
      data["WCH"] = String(WiFi.channel());

      // Ethernet infos
      data["EPR"] = F("dhcp");
      data["EGW"] = F("0.0.0.0");
      data["EMSK"] = F("0.0.0.0");
      data["EADR"] = F("0.0.0.0");
      data["EMAC"] = WifiMan::getMacAddress();
      data["ECBL"] = F("down");
      data["EBCST"] = "";

      data["APLCONN"] = 1; // appliance connected
      data["ICONN"] = 0;   // internet connected

      data["CBTYPE"] = F("miniembplug"); // CBox model
      data["sendmsg"] = F("2.1.2 2021-10-12 12:22:53");
      data["plzbridge"] = F("2.2.1 2024-11-06 15:47:08");
      data["SYSTEM"] = F("2.5.4 2024-11-06 15:50:16 (37ef0a2)");

      data["CLOUD_ENABLED"] = false;

      // ----- Values from stove -----
      data["SN"] = staticData.SN;
      data["SNCHK"] = staticData.SNCHK;
      data["MBTYPE"] = staticData.MBTYPE;
      data["MOD"] = staticData.MOD;
      data["VER"] = staticData.VER;
      data["CORE"] = staticData.CORE;
      data["FWDATE"] = staticData.FWDATE;
      data["FLUID"] = staticData.FLUID;
      data["SPLMIN"] = staticData.SPLMIN;
      data["SPLMAX"] = staticData.SPLMAX;
      data["UICONFIG"] = staticData.UICONFIG;
      data["HWTYPE"] = staticData.HWTYPE;
      data["DSPTYPE"] = staticData.DSPTYPE;
      data["DSPFWVER"] = staticData.DSPFWVER;
      data["CONFIG"] = staticData.CONFIG;
      data["PELLETTYPE"] = staticData.PELLETTYPE;
      data["PSENSTYPE"] = staticData.PSENSTYPE;
      data["PSENSLMAX"] = staticData.PSENSLMAX;
      data["PSENSLTSH"] = staticData.PSENSLTSH;
      data["PSENSLMIN"] = staticData.PSENSLMIN;
      data["MAINTPROBE"] = staticData.MAINTPROBE;
      data["STOVETYPE"] = staticData.STOVETYPE;
      data["FAN2TYPE"] = staticData.FAN2TYPE;
      data["FAN2MODE"] = staticData.FAN2MODE;
      data["BLEMBMODE"] = staticData.BLEMBMODE;
      data["BLEDSPMODE"] = staticData.BLEDSPMODE;
      data["CHRONOTYPE"] = 0; // disable chronothermostat (no planning) (enabled if > 1)
      data["AUTONOMYTYPE"] = staticData.AUTONOMYTYPE;
      data["NOMINALPWR"] = staticData.NOMINALPWR;
    }
  }
  else if (cmd == F("GET TIME"))
  {
    cmdProcessed = true;
    palaCategory = F("TIME");

    Palazzetti::DateTimeData dateTimeData;
    cmdSuccess = _Pala.getDateTime(dateTimeData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["STOVE_DATETIME"] = dateTimeData.STOVE_DATETIME;
      data["STOVE_WDAY"] = dateTimeData.STOVE_WDAY;

      // kept for the clock: the stove clock is used while NTP never answered since boot
      // (GET TIME is part of every publish, so it stays up to date)
      const char *s = dateTimeData.STOVE_DATETIME;
      if (strlen(s) == 19 && atoi(s) >= 2020 && dateTimeData.STOVE_WDAY >= 1 && dateTimeData.STOVE_WDAY <= 7)
      {
        _stoveClockSecond = (dateTimeData.STOVE_WDAY - 1) * 86400L + atoi(s + 11) * 3600L + atoi(s + 14) * 60 + atoi(s + 17);
        _stoveClockReadMillis = millis();
      }
    }
  }
  else if (cmd == F("GET TMPS"))
  {
    cmdProcessed = true;
    palaCategory = F("TMPS");

    Palazzetti::AllTempsData allTempsData;
    cmdSuccess = _Pala.getAllTemps(allTempsData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      addFloat(data, "T1", allTempsData.T1);
      addFloat(data, "T2", allTempsData.T2);
      addFloat(data, "T3", allTempsData.T3);
      addFloat(data, "T4", allTempsData.T4);
      addFloat(data, "T5", allTempsData.T5);
    }
  }
  else if (cmd == F("GET POWR"))
  {
    cmdProcessed = true;
    palaCategory = F("POWR");

    Palazzetti::PowerData powerData;
    cmdSuccess = _Pala.getPower(powerData);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["PWR"] = powerData.PWR;
      addFloat(data, "FDR", powerData.FDR);
    }
  }
  else if (cmd == F("GET SERN"))
  {
    cmdProcessed = true;
    palaCategory = F("SERN");

    char SN[28];
    cmdSuccess = _Pala.getSN(&SN);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["SN"] = SN;
    }
  }

  return cmdSuccess;
}

Palazzetti::CommandResult WPalaControl::executePalaCmdSet(const String &cmd, JsonObject &data, JsonObject &info, const __FlashStringHelper *&palaCategory, bool &cmdProcessed, uint8_t cmdParamNumber, const uint16_t *cmdParams)
{
  Palazzetti::CommandResult cmdSuccess = Palazzetti::CommandResult::ERROR; // until a stove call sets it

  auto addFloat = [](JsonObject &obj, const char *key, float val)
  {
    char buf[10];
    dtostrf(val, 1, 2, buf);
    obj[key] = serialized(buf);
  };

  // Helper to check that a parameter is not above maxValue, if not set error message in info and return false
  auto paramInRange = [&](uint8_t index, uint16_t maxValue) -> bool
  {
    if (cmdParams[index] > maxValue)
    {
      info["MSG"] = String(F("Incorrect Parameter Value : ")) + cmdParams[index];
      return false;
    }
    return true;
  };

  // Helper to check if the number of parameters is correct for the command and that none is above maxValue,
  // if not set error message in info and return false
  // maxValue defaults to 0xFF: most library functions take uint8_t, a bigger value would be silently truncated
  auto requireParams = [&](byte expected, uint16_t maxValue = 0xFF) -> bool
  {
    if (cmdParamNumber != expected)
    {
      info["MSG"] = String(F("Incorrect Parameter Number : ")) + cmdParamNumber;
      return false;
    }
    for (uint8_t i = 0; i < expected; i++)
      if (!paramInRange(i, maxValue))
        return false;
    return true;
  };

  if (cmd.startsWith(F("SET CDAY ")))
  {
    cmdProcessed = true;
    palaCategory = F("CHRD");

    if (requireParams(3))
    {
      cmdSuccess = _Pala.setChronoDay(cmdParams[0], cmdParams[1], cmdParams[2]);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        char dayName[3] = {'D', 'X', 0};
        char memoryName[3] = {'M', 'X', 0};
        char programName[3] = {'P', 'X', 0};

        dayName[1] = cmdParams[0] + '0';
        memoryName[1] = cmdParams[1] + '0';
        programName[1] = cmdParams[2] + '0';

        JsonObject dx = data[dayName].to<JsonObject>();
        if (cmdParams[2])
          dx[memoryName] = programName;
        else
          dx[memoryName] = F("OFF");
      }
    }
  }
  else if (cmd.startsWith(F("SET CPRD ")))
  {
    cmdProcessed = true;
    palaCategory = F("CHRD");

    if (requireParams(6))
    {
      cmdSuccess = _Pala.setChronoPrg(cmdParams[0], cmdParams[1], cmdParams[2], cmdParams[3], cmdParams[4], cmdParams[5]);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        char programName[3] = {'P', 'X', 0};
        char time[6] = {'0', '0', ':', '0', '0', 0};

        programName[1] = cmdParams[0] + '0';
        JsonObject px = data[programName].to<JsonObject>();
        px["CHRSETP"] = (float)cmdParams[1];
        time[0] = cmdParams[2] / 10 + '0';
        time[1] = cmdParams[2] % 10 + '0';
        time[3] = cmdParams[3] / 10 + '0';
        time[4] = cmdParams[3] % 10 + '0';
        px["START"] = time;
        time[0] = cmdParams[4] / 10 + '0';
        time[1] = cmdParams[4] % 10 + '0';
        time[3] = cmdParams[5] / 10 + '0';
        time[4] = cmdParams[5] % 10 + '0';
        px["STOP"] = time;
      }
    }
  }
  else if (cmd.startsWith(F("SET CSET ")))
  {
    cmdProcessed = true;

    if (requireParams(2))
      cmdSuccess = _Pala.setChronoSetpoint(cmdParams[0], cmdParams[1]);
  }
  else if (cmd.startsWith(F("SET CSPH ")))
  {
    cmdProcessed = true;

    if (requireParams(2))
      cmdSuccess = _Pala.setChronoStopHH(cmdParams[0], cmdParams[1]);
  }
  else if (cmd.startsWith(F("SET CSPM ")))
  {
    cmdProcessed = true;

    if (requireParams(2))
      cmdSuccess = _Pala.setChronoStopMM(cmdParams[0], cmdParams[1]);
  }
  else if (cmd.startsWith(F("SET CSST ")))
  {
    cmdProcessed = true;
    palaCategory = F("CHRD");

    if (requireParams(1))
    {
      uint8_t CHRSTATUSResult;
      cmdSuccess = _Pala.setChronoStatus(cmdParams[0], &CHRSTATUSResult);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        data["CHRSTATUS"] = CHRSTATUSResult;

        // stove chrono switched on (app, Home Assistant, Chrono page)
        if (CHRSTATUSResult)
          stoveChronoTakesOver();
        // Home Assistant "Chrono" switch and "Current program" sensor
        mqttPublishWpcl();
      }
    }
  }
  else if (cmd.startsWith(F("SET CHRO ")))
  {
    // chrono in use switched off (0) or on (1): the stove chrono (as SET CSST) or the WPalaControl chrono (saved, not sent to
    // the stove, see executePalaCmd)
    cmdProcessed = true;

    if (requireParams(1, 1))
    {
      if (_chronoSource == ChronoSource::Stove)
      {
        palaCategory = F("CHRD");
        uint8_t CHRSTATUSResult;
        cmdSuccess = _Pala.setChronoStatus(cmdParams[0], &CHRSTATUSResult);
        if (cmdSuccess == Palazzetti::CommandResult::OK)
        {
          data["CHRSTATUS"] = CHRSTATUSResult;
          mqttPublishWpcl();
        }
      }
      // the WPalaControl chrono publishes its change of state (see chronoRestart and chronoRun)
      else if (chronoEnable(cmdParams[0]))
        cmdSuccess = Palazzetti::CommandResult::OK;
      else
        info["MSG"] = F("Chrono hasn't been saved");
    }
  }
  else if (cmd.startsWith(F("SET TIMR ")))
  {
    // Timer started (not sent to the stove): switches the stove off (0) or on (1) after the minutes given (1..1440)
    cmdProcessed = true;

    if (requireParams(2, 1440) && paramInRange(0, 1))
    {
      if (!cmdParams[1])
        info["MSG"] = F("Incorrect Parameter Value : 0");
      else
      {
        timerStart(cmdParams[0] ? ChronoSwitch::On : ChronoSwitch::Off, cmdParams[1]);
        cmdSuccess = Palazzetti::CommandResult::OK;
      }
    }
  }
  else if (cmd == F("SET TIMC"))
  {
    // Timer cancelled
    cmdProcessed = true;
    timerCancel();
    cmdSuccess = Palazzetti::CommandResult::OK;
  }
  else if (cmd.startsWith(F("SET CSTH ")))
  {
    cmdProcessed = true;

    if (requireParams(2))
      cmdSuccess = _Pala.setChronoStartHH(cmdParams[0], cmdParams[1]);
  }
  else if (cmd.startsWith(F("SET CSTM ")))
  {
    cmdProcessed = true;

    if (requireParams(2))
      cmdSuccess = _Pala.setChronoStartMM(cmdParams[0], cmdParams[1]);
  }
  else if (cmd == F("SET FN2D"))
  {
    cmdProcessed = true;
    palaCategory = F("FAND");

    Palazzetti::SetRoomFanResult setRoomFanResult;
    cmdSuccess = _Pala.setRoomFanDown(&setRoomFanResult);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      if (setRoomFanResult.isPWRValid)
        data["PWR"] = setRoomFanResult.PWR;
      data["F2L"] = setRoomFanResult.F2L;
      data["F2LF"] = setRoomFanResult.F2LF;
    }
  }
  else if (cmd == F("SET FN2U"))
  {
    cmdProcessed = true;
    palaCategory = F("FAND");

    Palazzetti::SetRoomFanResult setRoomFanResult;
    cmdSuccess = _Pala.setRoomFanUp(&setRoomFanResult);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      if (setRoomFanResult.isPWRValid)
        data["PWR"] = setRoomFanResult.PWR;
      data["F2L"] = setRoomFanResult.F2L;
      data["F2LF"] = setRoomFanResult.F2LF;
    }
  }
  else if (cmd.startsWith(F("SET FN3L ")))
  {
    cmdProcessed = true;
    palaCategory = F("FAND");

    if (requireParams(1))
    {
      uint16_t F3LResult;
      cmdSuccess = _Pala.setRoomFan3(cmdParams[0], &F3LResult);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        data["F3L"] = F3LResult;
      }
    }
  }
  else if (cmd.startsWith(F("SET FN4L ")))
  {
    cmdProcessed = true;
    palaCategory = F("FAND");

    if (requireParams(1))
    {
      uint16_t F4LResult;
      cmdSuccess = _Pala.setRoomFan4(cmdParams[0], &F4LResult);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        data["F4L"] = F4LResult;
      }
    }
  }
  else if (cmd.startsWith(F("SET FN3S ")))
  {
    cmdProcessed = true;
    palaCategory = F("FAND");

    if (requireParams(1))
    {
      float F3SResult;
      cmdSuccess = _Pala.setSetPointFan3(cmdParams[0], &F3SResult);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
        addFloat(data, "F3S", F3SResult);
    }
  }
  else if (cmd.startsWith(F("SET FN4S ")))
  {
    cmdProcessed = true;
    palaCategory = F("FAND");

    if (requireParams(1))
    {
      float F4SResult;
      cmdSuccess = _Pala.setSetPointFan4(cmdParams[0], &F4SResult);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
        addFloat(data, "F4S", F4SResult);
    }
  }
  else if (cmd.startsWith(F("SET HPAR ")))
  {
    cmdProcessed = true;
    palaCategory = F("HPAR");

    // hidden parameter number is uint8_t, its value is uint16_t
    if (requireParams(2, 0xFFFF) && paramInRange(0, 0xFF))
    {
      cmdSuccess = _Pala.setHiddenParameter(cmdParams[0], cmdParams[1]);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        data[String(F("HPAR")) + cmdParams[0]] = cmdParams[1];
      }
    }
  }
  else if (cmd.startsWith(F("SET PARM ")))
  {
    cmdProcessed = true;
    palaCategory = F("PARM");

    if (requireParams(2))
    {
      cmdSuccess = _Pala.setParameter(cmdParams[0], cmdParams[1]);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        data[String(F("PAR")) + cmdParams[0]] = cmdParams[1];
      }
    }
  }
  else if (cmd.startsWith(F("SET POWR ")))
  {
    cmdProcessed = true;
    palaCategory = F("POWR");

    if (requireParams(1))
    {
      Palazzetti::SetPowerResult setPowerResult;
      cmdSuccess = _Pala.setPower(cmdParams[0], &setPowerResult);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        data["PWR"] = setPowerResult.PWR;
        if (setPowerResult.isF2LValid)
          data["F2L"] = setPowerResult.F2L;
        JsonArray fanlminmax = data["FANLMINMAX"].to<JsonArray>();
        fanlminmax.add(setPowerResult.FANLMINMAX[0]);
        fanlminmax.add(setPowerResult.FANLMINMAX[1]);
        fanlminmax.add(setPowerResult.FANLMINMAX[2]);
        fanlminmax.add(setPowerResult.FANLMINMAX[3]);
        fanlminmax.add(setPowerResult.FANLMINMAX[4]);
        fanlminmax.add(setPowerResult.FANLMINMAX[5]);
      }
    }
  }
  else if (cmd == F("SET PWRD"))
  {
    cmdProcessed = true;
    palaCategory = F("POWR");

    Palazzetti::SetPowerResult setPowerResult;
    cmdSuccess = _Pala.setPowerDown(&setPowerResult);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["PWR"] = setPowerResult.PWR;
      if (setPowerResult.isF2LValid)
        data["F2L"] = setPowerResult.F2L;
      JsonArray fanlminmax = data["FANLMINMAX"].to<JsonArray>();
      fanlminmax.add(setPowerResult.FANLMINMAX[0]);
      fanlminmax.add(setPowerResult.FANLMINMAX[1]);
      fanlminmax.add(setPowerResult.FANLMINMAX[2]);
      fanlminmax.add(setPowerResult.FANLMINMAX[3]);
      fanlminmax.add(setPowerResult.FANLMINMAX[4]);
      fanlminmax.add(setPowerResult.FANLMINMAX[5]);
    }
  }
  else if (cmd == F("SET PWRU"))
  {
    cmdProcessed = true;
    palaCategory = F("POWR");

    Palazzetti::SetPowerResult setPowerResult;
    cmdSuccess = _Pala.setPowerUp(&setPowerResult);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
    {
      data["PWR"] = setPowerResult.PWR;
      if (setPowerResult.isF2LValid)
        data["F2L"] = setPowerResult.F2L;
      JsonArray fanlminmax = data["FANLMINMAX"].to<JsonArray>();
      fanlminmax.add(setPowerResult.FANLMINMAX[0]);
      fanlminmax.add(setPowerResult.FANLMINMAX[1]);
      fanlminmax.add(setPowerResult.FANLMINMAX[2]);
      fanlminmax.add(setPowerResult.FANLMINMAX[3]);
      fanlminmax.add(setPowerResult.FANLMINMAX[4]);
      fanlminmax.add(setPowerResult.FANLMINMAX[5]);
    }
  }
  else if (cmd.startsWith(F("SET RFAN ")))
  {
    cmdProcessed = true;
    palaCategory = F("FAND");

    if (requireParams(1))
    {
      Palazzetti::SetRoomFanResult setRoomFanResult;
      cmdSuccess = _Pala.setRoomFan(cmdParams[0], &setRoomFanResult);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        if (setRoomFanResult.isPWRValid)
          data["PWR"] = setRoomFanResult.PWR;
        data["F2L"] = setRoomFanResult.F2L;
        data["F2LF"] = setRoomFanResult.F2LF;
      }
    }
  }
  else if (cmd.startsWith(F("SET SETP ")))
  {
    cmdProcessed = true;
    palaCategory = F("SETP");

    if (requireParams(1))
    {
      float SETPResult;
      cmdSuccess = _Pala.setSetpoint((uint8_t)cmdParams[0], &SETPResult);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
        addFloat(data, "SETP", SETPResult);
    }
  }
  else if (cmd.startsWith(F("SET SLNT ")))
  {
    cmdProcessed = true;
    palaCategory = F("FAND");

    if (requireParams(1))
    {
      Palazzetti::SetSilentModeResult setSilentModeResult;
      cmdSuccess = _Pala.setSilentMode(cmdParams[0], &setSilentModeResult);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        data["SLNT"] = setSilentModeResult.SLNT;
        data["PWR"] = setSilentModeResult.PWR;
        data["F2L"] = setSilentModeResult.F2L;
        data["F2LF"] = setSilentModeResult.F2LF;
        if (setSilentModeResult.isF3LF4LValid)
        {
          data["F3L"] = setSilentModeResult.F3L;
          data["F4L"] = setSilentModeResult.F4L;
        }
      }
    }
  }
  else if (cmd == F("SET STPD"))
  {
    cmdProcessed = true;
    palaCategory = F("SETP");

    float SETPResult;
    cmdSuccess = _Pala.setSetPointDown(&SETPResult);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
      addFloat(data, "SETP", SETPResult);
  }
  else if (cmd.startsWith(F("SET STPF ")))
  {
    cmdProcessed = true;
    palaCategory = F("SETP");

    if (cmdParamNumber != 2)
      info["MSG"] = String(F("Incorrect Parameter Number : ")) + cmdParamNumber;
    else if (cmdParams[1] > 80 || cmdParams[1] % 20 != 0)
    {
      char msgBuf[64];
      snprintf(msgBuf, sizeof(msgBuf), "Incorrect Parameter Value : %u.%02u", cmdParams[0], cmdParams[1]);
      info["MSG"] = msgBuf;
    }

    // convert splitted float string back to float
    float setPointFloat = cmdParams[1]; // load decimal part
    setPointFloat /= 100.0f;
    setPointFloat += cmdParams[0]; // load integer part

    if (info["MSG"].isNull())
    {
      float SETPResult;
      cmdSuccess = _Pala.setSetpoint(setPointFloat, &SETPResult);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
        addFloat(data, "SETP", SETPResult);
    }
  }
  else if (cmd == F("SET STPU"))
  {
    cmdProcessed = true;
    palaCategory = F("SETP");

    float SETPResult;
    cmdSuccess = _Pala.setSetPointUp(&SETPResult);

    if (cmdSuccess == Palazzetti::CommandResult::OK)
      addFloat(data, "SETP", SETPResult);
  }
  else if (cmd.startsWith(F("SET TIME ")))
  {
    cmdProcessed = true;
    palaCategory = F("TIME");

    if (cmdParamNumber != 6)
      info["MSG"] = String(F("Incorrect Parameter Number : ")) + cmdParamNumber;

    // Check if date is valid
    else if (cmdParams[0] < 2000 || cmdParams[0] > 2099)
      info["MSG"] = F("Incorrect Year");
    else if (cmdParams[1] < 1 || cmdParams[1] > 12)
      info["MSG"] = F("Incorrect Month");
    else if ((cmdParams[2] < 1 || cmdParams[2] > 31) ||
             ((cmdParams[1] == 4 || cmdParams[1] == 6 || cmdParams[1] == 9 || cmdParams[1] == 11) && cmdParams[2] > 30) ||                        // 30 days month control
             (cmdParams[1] == 2 && cmdParams[2] > 29) ||                                                                                          // February leap year control
             (cmdParams[1] == 2 && cmdParams[2] == 29 && !(((cmdParams[0] % 4 == 0) && (cmdParams[0] % 100 != 0)) || (cmdParams[0] % 400 == 0)))) // February not leap year control
      info["MSG"] = F("Incorrect Day");
    else if (cmdParams[3] > 23)
      info["MSG"] = F("Incorrect Hour");
    else if (cmdParams[4] > 59)
      info["MSG"] = F("Incorrect Minute");
    else if (cmdParams[5] > 59)
      info["MSG"] = F("Incorrect Second");

    if (info["MSG"].isNull())
    {
      Palazzetti::DateTimeData dateTimeData;
      cmdSuccess = _Pala.setDateTime(cmdParams[0], cmdParams[1], cmdParams[2], cmdParams[3], cmdParams[4], cmdParams[5], &dateTimeData);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        data["STOVE_DATETIME"] = dateTimeData.STOVE_DATETIME;
        data["STOVE_WDAY"] = dateTimeData.STOVE_WDAY;
      }
    }
  }
  else if (cmd == F("SET LABL") || cmd.startsWith(F("SET LABL ")))
  {
    // return success without actually changing the label
    cmdProcessed = true;
    palaCategory = F("LABL");
    cmdSuccess = Palazzetti::CommandResult::OK;

    data["LABEL"] = WiFi.getHostname();
  }

  return cmdSuccess;
}

Palazzetti::CommandResult WPalaControl::executePalaCmdExt(const String &cmd, JsonObject &data, JsonObject &info, const __FlashStringHelper *&palaCategory, bool &cmdProcessed, uint8_t cmdParamNumber, const uint16_t *cmdParams)
{
  Palazzetti::CommandResult cmdSuccess = Palazzetti::CommandResult::ERROR; // until a stove call sets it

  if (cmd.startsWith(F("EXT ADRD")))
  {
    cmdProcessed = true;
    palaCategory = F("ADRD");

    if (cmdParamNumber != 2 && cmdParamNumber != 3)
      info["MSG"] = String(F("Incorrect Parameter Number : ")) + cmdParamNumber;
    else
    {
      // the third parameter was designed for Micronova MB and is not used in Fumis board

      uint16_t ADDR_DATA;
      cmdSuccess = _Pala.readData(cmdParams[0], cmdParams[1], &ADDR_DATA);

      if (cmdSuccess == Palazzetti::CommandResult::OK)
      {
        String addrName(F("ADDR_"));
        // append the first parameter as hex string
        addrName += String(cmdParams[0], HEX);
        data[addrName] = ADDR_DATA;
      }
    }
  }
#if DEVELOPPER_MODE
  // To be used only if you have good knowledge of Alpha motherboard
  else if (cmd.startsWith(F("EXT ADWR")))
  {
    cmdProcessed = true;
    palaCategory = F("ADWR");

    if (cmdParamNumber != 3 && cmdParamNumber != 4)
      info["MSG"] = String(F("Incorrect Parameter Number : ")) + cmdParamNumber;
    else
    {
      // the fourth parameter was designed for Micronova MB and is not used in Fumis board

      cmdSuccess = _Pala.writeData(cmdParams[0], cmdParams[1], cmdParams[2]);
    }
  }
#endif

  return cmdSuccess;
}

void WPalaControl::publishTick()
{
  LOG_SERIAL_PRINTLN(F("PublishTick"));

  // if MQTT protocol is enabled and connected then publish Core, Wifi and WPalaControl status
  if (_ha.protocol == HaProtocol::Mqtt && _mqttMan.connected())
  {
    mqttPublishAllStatus(_mqttMan);
  }

  // array of commands to execute
  const __FlashStringHelper *cmdList[] = {
      F("GET STAT"),
      F("GET TMPS"),
      F("GET FAND"),
      F("GET CNTR"),
      F("GET TIME"),
      F("GET SETP"),
      F("GET POWR"),
      F("GET DPRS")};

  // start of the publish session (MQTT commands can't run during it: they come from _mqttMan.loop())
  _haSendFailed = false;

  // execute commands
  bool stoveAnswered = true;
  for (const __FlashStringHelper *cmd : cmdList)
  {
    JsonDocument json;
    // execute command with publish flag to true
    if (!executePalaCmd(cmd, json, true))
    {
      stoveAnswered = false;
      break;
    }
  }

  // stove chrono switched on at the stove panel while the WPalaControl chrono runs the stove (once it was switched off)
  if (stoveAnswered && _chronoSource == ChronoSource::WPalaControl && !_stoveChronoOffPending)
  {
    uint16_t chronoStatus; // bit 0: stove chrono on (see Palazzetti::setChronoStatus)
    if (_Pala.readData(0x207e, true, &chronoStatus) == Palazzetti::CommandResult::OK && (chronoStatus & 1))
      stoveChronoTakesOver();
  }

  // WPalaControl chrono state (the stove chrono isn't read when the stove didn't answer: one more timeout)
  if (!mqttPublishWpcl(stoveAnswered))
    _haSendFailed = true;

  // session result, for the status
  _haSendResult = _haSendFailed ? 0 : 1;

  broadcastMqttStatus();
}

//------------------------------------------
// Where the time comes from: network time (NTP), then the module clock once NTP is lost (it keeps running, see
// TimeManager::getNtpState), the stove clock when NTP never answered since boot (from the last GET TIME, see executePalaCmd)
WPalaControl::ClockSource WPalaControl::clockSource()
{
  switch (TimeManager::getNtpState())
  {
  case TimeManager::NtpState::Synced:
    return ClockSource::Ntp;
  case TimeManager::NtpState::Lost:
    return ClockSource::Module;
  default:
    return _stoveClockSecond >= 0 ? ClockSource::Stove : ClockSource::None;
  }
}

//------------------------------------------
// Current second of the week (Monday 00:00:00 = 0), read from the current clock, -1 when the time is unknown
int32_t WPalaControl::clockSecondOfWeek()
{
  switch (clockSource())
  {
  case ClockSource::Ntp:
  case ClockSource::Module:
  {
    time_t now = time(nullptr);
    struct tm tmInfo;
    localtime_r(&now, &tmInfo);
    return ((tmInfo.tm_wday + 6) % 7) * 86400L + tmInfo.tm_hour * 3600L + tmInfo.tm_min * 60 + tmInfo.tm_sec;
  }
  case ClockSource::Stove:
    return (_stoveClockSecond + (millis() - _stoveClockReadMillis) / 1000) % 604800L;
  default:
    return -1;
  }
}

//------------------------------------------
// Current minute of the week (Monday 00:00 = 0), -1 when the time is unknown
int16_t WPalaControl::clockMinuteOfWeek()
{
  int32_t sow = clockSecondOfWeek();
  return sow < 0 ? -1 : sow / 60;
}

//------------------------------------------
// A change of clock source is sent to the web pages and published (Home Assistant "Time source")
void WPalaControl::clockRun()
{
  ClockSource source = clockSource();
  if (source == _lastClockSource)
    return;
  _lastClockSource = source;

  JsonDocument status;
  fillStatusJSON(status);
  _sse.broadcast(status);
  if (_ha.protocol == HaProtocol::Mqtt && _mqttMan.connected())
    mqttPublishAllStatus(_mqttMan);
}

//------------------------------------------
// When the WPalaControl chrono runs the stove (chosen on the Chrono page, configuration restored, boot), the stove chrono
// is switched off, as both would switch the stove. Tried again every 30 seconds while the stove doesn't answer or refuses
// (the WPalaControl chrono stays paused until then); dropped when the stove chrono is chosen again.
void WPalaControl::switchStoveChronoOff()
{
  _stoveChronoOffLastTryMillis = millis();

  if (_chronoSource != ChronoSource::WPalaControl)
  {
    _stoveChronoOffPending = false;
    return;
  }

  uint16_t chronoStatus; // bit 0: stove chrono on (see Palazzetti::setChronoStatus)
  if (_Pala.readData(0x207e, true, &chronoStatus) != Palazzetti::CommandResult::OK)
    return;

  JsonDocument json;
  if (!(chronoStatus & 1))
    _stoveChronoOffPending = false;
  else if (executePalaCmd(F("SET CSST 0"), json, true))
  {
    _stoveChronoOffPending = false;
    LOG_SERIAL_PRINTLN(F("WPalaControl chrono runs the stove: stove chrono switched off"));
  }
}

//------------------------------------------
// The stove chrono was switched on (SET CSST, stove panel) while the WPalaControl chrono runs the stove: both would switch the
// stove, so the stove chrono becomes the one used (saved; the engine stops at its next run and publishes it)
void WPalaControl::stoveChronoTakesOver()
{
  if (_chronoSource != ChronoSource::WPalaControl)
    return;

  _chronoSource = ChronoSource::Stove;
  saveConfig();
  LOG_SERIAL_PRINTLN(F("Stove chrono switched on: WPalaControl chrono no longer used"));
}

//------------------------------------------
// WPalaControl chrono engine, called by appRun every 10 seconds. At each change of the slot in progress:
//   - a slot starts: its program is applied (setpoint, power, fans), then the stove switched on
//   - a slot ends without another one following: the stove is switched off (offBetweenSlots)
// When the chrono starts running (switched on, saved, time known again, boot), the slot in progress is applied; between slots
// the stove is left as it is until the next change. Paused while the time is unknown: nothing is switched.
// reapplyHourly: the slot settings are applied again every hour (manual changes last until then).
// The settings are sent once; switching the stove on or off is tried again until done (see chronoSwitchRetry)
WPalaControl::ChronoState WPalaControl::chronoState()
{
  if (_chronoSource != ChronoSource::WPalaControl || !_chrono.enabled)
    return ChronoState::Off;
  if (_chronoSlotStart == CHRONO_NOT_RUNNING)
    return ChronoState::Paused;
  return _chronoSlotStart < 0 ? ChronoState::Gap : ChronoState::Slot;
}

void WPalaControl::chronoRun()
{
  int16_t mow = clockMinuteOfWeek();
  int16_t slotStart = CHRONO_NOT_RUNNING;
  if (_chronoSource == ChronoSource::WPalaControl && _chrono.enabled && _Pala.isInitialized() && !_stoveChronoOffPending && mow >= 0)
    slotStart = _chrono.slotStartAt(mow);

  bool slotChanged = slotStart != _chronoSlotStart;
  if (slotChanged)
  {
    bool wasRunning = _chronoSlotStart != CHRONO_NOT_RUNNING;
    _chronoSlotStart = slotStart;
    // a switch of the chrono still being retried is dropped: the new slot decides (one of the Timer is kept, unless the
    // new slot switches the stove itself)
    if (!_chronoSwitchTimer)
      _chronoSwitchPending = ChronoSwitch::None;
    if (slotStart >= 0)
    {
      chronoApplyProgram(*_chrono.programOfSlot(slotStart));
      chronoSwitchRequest(ChronoSwitch::On);
    }
    else if (slotStart == -1 && wasRunning && _chrono.offBetweenSlots)
      chronoSwitchRequest(ChronoSwitch::Off);
  }
  else if (slotStart >= 0 && _chrono.reapplyHourly && millis() - _chronoLastApplyMillis >= 3600000UL)
  {
    chronoApplyProgram(*_chrono.programOfSlot(slotStart));
    // a switch of the Timer still being tried again is kept (only a new slot replaces it)
    if (_chronoSwitchTimer && _chronoSwitchPending != ChronoSwitch::None)
      chronoSwitchRetry();
    else
      chronoSwitchRequest(ChronoSwitch::On);
  }
  else
    chronoSwitchRetry();

  // status sent to the web pages when the slot or the state changes (switched off, or the stove chrono chosen, change the
  // state without changing the slot)
  ChronoState state = chronoState();
  if (slotChanged || state != _chronoLastState)
  {
    _chronoLastState = state;
    JsonDocument status;
    fillStatusJSON(status);
    _sse.broadcast(status);
    mqttPublishWpcl();
  }
}

//------------------------------------------
// Publish the chrono and Timer state (category WPCL: values of WPalaControl, not a Palazzetti category, all in each message;
// Home Assistant "Current program", "Chrono", "Timer" and "Set timer"):
//   CHRONO_PROGRAM: program of the slot in progress, "Between slots", "Paused" ("Paused: no time" while the time is unknown),
//                   "Chrono off", or "Stove chrono" when the stove chrono is used
//   CHRONO_ENABLED: the chrono in use (stove or WPalaControl) on (1) or off (0), Home Assistant "Chrono" switch; the
//                   stove chrono is read from the stove (readStove, and only while the stove answered its last command: no
//                   timeout for every Timer or chrono change while it doesn't), not published when it isn't read
//   TIMER: "On at 12:30", "Off at 06:30 tomorrow" ("On in 45 min" while the time is unknown), "No timer"
//   TIMER_SET: option of the Home Assistant "Set timer" select: "No timer", "On in 1 h"... ("Other" for another delay)
// (keys at most 14 characters: the topic buffer of mqttPublishData fits "/WPCL/CHRONO_PROGRAM")
// Returns false when MQTT is used and the publish failed
bool WPalaControl::mqttPublishWpcl(bool readStove /* = true */)
{
  if (_ha.protocol != HaProtocol::Mqtt)
    return true;

  JsonDocument json;
  JsonObject data = json["DATA"].to<JsonObject>();
  const WPalaControlChrono::Program *prog;

  if (_chronoSource == ChronoSource::WPalaControl)
    data[F("CHRONO_ENABLED")] = _chrono.enabled ? 1 : 0;
  else if (readStove && _stoveConnected)
  {
    uint16_t chronoStatus; // bit 0: stove chrono on (see Palazzetti::setChronoStatus)
    if (_Pala.readData(0x207e, true, &chronoStatus) == Palazzetti::CommandResult::OK)
      data[F("CHRONO_ENABLED")] = chronoStatus & 1;
  }

  switch (chronoState())
  {
  case ChronoState::Off:
    data[F("CHRONO_PROGRAM")] = _chronoSource == ChronoSource::Stove ? F("Stove chrono") : F("Chrono off");
    break;
  case ChronoState::Paused:
    data[F("CHRONO_PROGRAM")] = clockSource() == ClockSource::None ? F("Paused: no time") : F("Paused");
    break;
  case ChronoState::Gap:
    data[F("CHRONO_PROGRAM")] = F("Between slots");
    break;
  case ChronoState::Slot: // program always found (_chronoSlotStart is reset when the chrono changes), checked anyway
    prog = _chrono.programOfSlot(_chronoSlotStart);
    if (prog)
      data[F("CHRONO_PROGRAM")] = prog->name;
    break;
  }

  if (_timerAction == ChronoSwitch::None)
    data[F("TIMER")] = F("No timer");
  else
  {
    const char *action = _timerAction == ChronoSwitch::On ? "On" : "Off";
    int16_t end = timerEndMinuteOfWeek(), now = clockMinuteOfWeek();
    char text[24];
    if (end < 0)
    {
      unsigned long elapsed = millis() - _timerStartMillis;
      snprintf_P(text, sizeof(text), PSTR("%s in %lu min"), action, elapsed >= _timerDurationMillis ? 0 : (_timerDurationMillis - elapsed + 59999) / 60000);
    }
    else
      snprintf_P(text, sizeof(text), PSTR("%s at %02u:%02u%s"), action, end % 1440 / 60, end % 60, end / 1440 != now / 1440 ? " tomorrow" : "");
    data[F("TIMER")] = text;
  }

  // option of the "Set timer" select matching the Timer (its whole delay: 30 min, 1, 2, 4 or 8 h)
  uint16_t minutes = _timerDurationMillis / 60000;
  if (_timerAction == ChronoSwitch::None)
    data[F("TIMER_SET")] = F("No timer");
  else if (minutes != 30 && minutes != 60 && minutes != 120 && minutes != 240 && minutes != 480)
    data[F("TIMER_SET")] = F("Other");
  else
  {
    char option[16];
    snprintf_P(option, sizeof(option), minutes < 60 ? PSTR("%s in %u min") : PSTR("%s in %u h"), _timerAction == ChronoSwitch::On ? "On" : "Off",
               minutes < 60 ? minutes : minutes / 60);
    data[F("TIMER_SET")] = option;
  }

  return mqttPublishData(F("WPCL"), json);
}

//------------------------------------------
bool WPalaControl::chronoEnable(bool enabled)
{
  if (_chrono.enabled == enabled)
    return true;

  _chrono.enabled = enabled;
  if (!saveConfig())
  {
    _chrono.enabled = !enabled;
    return false;
  }
  chronoRestart();
  return true;
}

//------------------------------------------
// True when a change of the WPalaControl chrono (before: as it was) matters now: chrono chosen or switched on or off, or
// another slot in progress, or its program changed (a change of its end is left to the engine)
bool WPalaControl::chronoChangedNow(const WPalaControlChrono &before, ChronoSource sourceBefore)
{
  if (sourceBefore != _chronoSource || before.enabled != _chrono.enabled)
    return true;

  int16_t mow = clockMinuteOfWeek();
  if (mow < 0)
    return false; // time unknown: the engine is paused
  int16_t slotStart = _chrono.slotStartAt(mow);
  if (slotStart != before.slotStartAt(mow))
    return true;
  if (slotStart < 0)
    return false;

  const WPalaControlChrono::Program *a = before.programOfSlot(slotStart), *b = _chrono.programOfSlot(slotStart);
  return strcmp(a->name, b->name) || a->setp != b->setp || a->power != b->power || a->fan != b->fan || a->fan3 != b->fan3 || a->fan4 != b->fan4;
}

//------------------------------------------
void WPalaControl::chronoRestart()
{
  _chronoSlotStart = CHRONO_NOT_RUNNING;
  _chronoLastRunMillis = millis() - 10000; // evaluated at the next loop
  // the engine publishes its changes of state; staying Off ("Chrono off", "Stove chrono", stove chrono on or off) is published here
  if (chronoState() == ChronoState::Off && _chronoLastState == ChronoState::Off)
    mqttPublishWpcl();
}

//------------------------------------------
// Apply the settings of a program (start of a slot, Save & apply, reapplyHourly), before the stove is switched on:
// setpoint, then power, room fan, fan 3 and fan 4. A setting left as it is (KEEP) is not sent, nor one the stove doesn't have
// (same capability tests as the Home Assistant discovery). Each command is sent through executePalaCmd, so its result is
// published like a command from the web page or MQTT. A command that fails is not retried: the settings are sent again
// at the next slot, or within the hour with reapplyHourly
void WPalaControl::chronoApplyProgram(const WPalaControlChrono::Program &prog)
{
  // counted even if the stove doesn't answer: reapplyHourly then tries again in an hour, not every 10 seconds
  _chronoLastApplyMillis = millis();

  // stove capabilities (read once from the stove, then kept by the Palazzetti library)
  Palazzetti::StaticData staticData;
  if (_Pala.getStaticData(staticData) != Palazzetti::CommandResult::OK)
    return;

  LOG_SERIAL_PRINTF_P(PSTR("WPalaControl chrono: program %s\n"), prog.name);

  char cmd[24];
  JsonDocument json; // answer of each command (not used, only published)

  // setpoint (always set, the program stores it in tenths of °C): 0.2° steps (SET STPF 20.4) when the "0.2° setpoint step"
  // option is on and the stove supports it (FLUID == 0), otherwise rounded to the nearest whole degree (SET SETP 20)
  if (_fineSetPoint && staticData.FLUID == 0)
    snprintf_P(cmd, sizeof(cmd), PSTR("SET STPF %u.%u"), prog.setp / 10, prog.setp % 10);
  else
    snprintf_P(cmd, sizeof(cmd), PSTR("SET SETP %u"), (prog.setp + 5) / 10);
  executePalaCmd(cmd, json, true);

  // heating power 1..5 (no power on STOVETYPE 8)
  if (prog.power != WPalaControlChrono::KEEP && staticData.STOVETYPE != 8)
  {
    snprintf_P(cmd, sizeof(cmd), PSTR("SET POWR %u"), prog.power);
    executePalaCmd(cmd, json, true);
  }
  // room fan 0..7 (0 Off, 6 High, 7 Auto), when the stove has one (FAN2TYPE > 1)
  if (prog.fan != WPalaControlChrono::KEEP && staticData.FAN2TYPE > 1)
  {
    snprintf_P(cmd, sizeof(cmd), PSTR("SET RFAN %u"), prog.fan);
    executePalaCmd(cmd, json, true);
  }

  // fan 3 and fan 4 0..5: their limits come from the stove.
  Palazzetti::AllStatusData allStatus;
  bool fanLimits = _Pala.getAllStatus(false, allStatus) == Palazzetti::CommandResult::OK;
  // fan 3 when FAN2TYPE > 3, fan 4 when FAN2TYPE > 2 (fan order is not the expected one, same tests as the Home Assistant discovery)
  if (prog.fan3 != WPalaControlChrono::KEEP && staticData.FAN2TYPE > 3)
  {
    snprintf_P(cmd, sizeof(cmd), PSTR("SET FN3L %u"), (fanLimits && allStatus.FANLMINMAX[3] == 1 && prog.fan3) ? 1 : prog.fan3);
    executePalaCmd(cmd, json, true);
  }
  if (prog.fan4 != WPalaControlChrono::KEEP && staticData.FAN2TYPE > 2)
  {
    snprintf_P(cmd, sizeof(cmd), PSTR("SET FN4L %u"), (fanLimits && allStatus.FANLMINMAX[5] == 1 && prog.fan4) ? 1 : prog.fan4);
    executePalaCmd(cmd, json, true);
  }
}

//------------------------------------------
// Ask the engine to switch the stove on or off (new request, or a retry of the one in progress), for the chrono or the Timer
// (fromTimer): tried right away, kept to be tried again by chronoRun when it isn't done
void WPalaControl::chronoSwitchRequest(ChronoSwitch target, bool fromTimer /* = false */)
{
  bool newRequest = _chronoSwitchPending != target;
  _chronoSwitchTimer = fromTimer;
  _chronoSwitchLastTryMillis = millis();
  ChronoSwitchResult result = chronoSwitchStove(target == ChronoSwitch::On);
  if (result == ChronoSwitchResult::Done)
  {
    _chronoSwitchPending = ChronoSwitch::None;
    return;
  }

  // new request, or Fire Stop started or ended: its own limit starts (see chronoSwitchRetry)
  bool fireStop = result == ChronoSwitchResult::FireStop;
  if (newRequest || fireStop != _chronoSwitchFireStop)
    _chronoSwitchSinceMillis = millis();
  _chronoSwitchFireStop = fireStop;
  _chronoSwitchPending = target;
}

//------------------------------------------
// Switch not done yet (see chronoSwitchRequest): tried again every 30 seconds, given up after 5 minutes (stove not answering,
// command refused) or 1 hour in Fire Stop
void WPalaControl::chronoSwitchRetry()
{
  if (_chronoSwitchPending == ChronoSwitch::None || millis() - _chronoSwitchLastTryMillis < 30000UL)
    return;

  if (millis() - _chronoSwitchSinceMillis >= (_chronoSwitchFireStop ? 3600000UL : 300000UL))
  {
    LOG_SERIAL_PRINTLN(_chronoSwitchFireStop ? F("WPalaControl chrono: stove not switched on, still in Fire Stop after 1 hour, given up")
                                             : F("WPalaControl chrono: stove not switched, given up after 5 minutes"));
    _chronoSwitchPending = ChronoSwitch::None;
    return;
  }

  chronoSwitchRequest(_chronoSwitchPending, _chronoSwitchTimer);
}

//------------------------------------------
// Switch the stove on or off, only when it isn't already. Done when there is nothing more to do: switched, already in that
// state, an alarm (left as it is), or a stove without on / off. Failed: the stove not answering, the command refused.
// FireStop: a stove in Fire Stop (still cooling) to be switched on
WPalaControl::ChronoSwitchResult WPalaControl::chronoSwitchStove(bool on)
{
  Palazzetti::StaticData staticData;
  if (_Pala.getStaticData(staticData) != Palazzetti::CommandResult::OK)
    return ChronoSwitchResult::Failed;
  if (staticData.STOVETYPE == 7 || staticData.STOVETYPE == 8)
    return ChronoSwitchResult::Done; // no on / off on this stove

  Palazzetti::StatusData status;
  if (_Pala.getStatus(status) != Palazzetti::CommandResult::OK)
    return ChronoSwitchResult::Failed;

  // same rule as the Overview and Home Assistant: on when the status is above 1, except Fire Stop (10)
  bool isOn = status.STATUS > 1 && status.STATUS != 10;
  if (status.STATUS >= 239 || isOn == on)
    return ChronoSwitchResult::Done;
  if (on && status.STATUS == 10)
    return ChronoSwitchResult::FireStop; // switched on once cooled down

  JsonDocument json;
  _chronoSwitching = true;
  bool done = executePalaCmd(on ? F("CMD ON") : F("CMD OFF"), json, true);
  _chronoSwitching = false;
  if (done)
    LOG_SERIAL_PRINTLN(on ? F("WPalaControl chrono: stove switched on") : F("WPalaControl chrono: stove switched off"));
  else
    LOG_SERIAL_PRINTLN(on ? F("WPalaControl chrono: stove not switched on, tried again in 30 seconds") : F("WPalaControl chrono: stove not switched off, tried again in 30 seconds"));
  return done ? ChronoSwitchResult::Done : ChronoSwitchResult::Failed;
}

//------------------------------------------
// Timer set (replaces the one running): the stove switched on or off after that many minutes
void WPalaControl::timerStart(ChronoSwitch action, uint16_t minutes)
{
  _timerAction = action;
  _timerStartMillis = millis();
  _timerDurationMillis = minutes * 60000UL;
  LOG_SERIAL_PRINTF_P(PSTR("Timer: stove %s in %u min\n"), action == ChronoSwitch::On ? "on" : "off", minutes);
  timerChanged();
}

//------------------------------------------
// Timer ended: the stove is switched through the engine (tried again until done, see chronoSwitchRequest)
void WPalaControl::timerRun()
{
  if (_timerAction == ChronoSwitch::None || millis() - _timerStartMillis < _timerDurationMillis)
    return;

  ChronoSwitch action = _timerAction;
  _timerAction = ChronoSwitch::None;
  LOG_SERIAL_PRINTLN(action == ChronoSwitch::On ? F("Timer: switching the stove on") : F("Timer: switching the stove off"));
  chronoSwitchRequest(action, true);
  timerChanged();
}

//------------------------------------------
void WPalaControl::timerCancel()
{
  if (_timerAction == ChronoSwitch::None)
    return;

  _timerAction = ChronoSwitch::None;
  LOG_SERIAL_PRINTLN(F("Timer cancelled"));
  timerChanged();
}

//------------------------------------------
// Timer set, ended or cancelled: sent to the web pages and published (Home Assistant "Timer" sensor)
void WPalaControl::timerChanged()
{
  JsonDocument status;
  fillStatusJSON(status);
  _sse.broadcast(status);
  mqttPublishWpcl();
}

//------------------------------------------
// When the running Timer ends, as a minute of the week of the current clock (from seconds: the same minute at every call),
// -1 when the time is unknown or no Timer runs
int16_t WPalaControl::timerEndMinuteOfWeek()
{
  int32_t sow = clockSecondOfWeek();
  if (_timerAction == ChronoSwitch::None || sow < 0)
    return -1;
  unsigned long elapsed = millis() - _timerStartMillis;
  unsigned long left = elapsed >= _timerDurationMillis ? 0 : (_timerDurationMillis - elapsed) / 1000;
  return ((sow + left) / 60) % 10080;
}

//------------------------------------------
// Compare the stove clock with the local time (NTP must be synchronized, stove communication initialized)
// and set it through SET TIME only when it drifts more than 60 seconds (or can't be read as a date),
// so the new stove time is also published (SSE and MQTT)
bool WPalaControl::stoveTimeSync()
{
  const long maxDrift = 60; // seconds

  // read the stove clock ("YYYY-MM-DD HH:MM:SS")
  Palazzetti::DateTimeData dateTimeData;
  if (_Pala.getDateTime(dateTimeData) != Palazzetti::CommandResult::OK)
  {
    LOG_SERIAL_PRINTLN(F("Stove clock synchronization failed: stove clock not read"));
    return false;
  }

  time_t now = time(nullptr);
  struct tm tmInfo;
  localtime_r(&now, &tmInfo);

  // same day: compare the times of day (a different day, or an unreadable clock, always sets it)
  const char *s = dateTimeData.STOVE_DATETIME;
  if (strlen(s) == 19 && atoi(s) == tmInfo.tm_year + 1900 && atoi(s + 5) == tmInfo.tm_mon + 1 && atoi(s + 8) == tmInfo.tm_mday)
  {
    long stoveSeconds = atoi(s + 11) * 3600L + atoi(s + 14) * 60L + atoi(s + 17);
    long localSeconds = tmInfo.tm_hour * 3600L + tmInfo.tm_min * 60L + tmInfo.tm_sec;
    long drift = localSeconds - stoveSeconds;
    if (labs(drift) <= maxDrift)
    {
      LOG_SERIAL_PRINTF_P(PSTR("Stove clock synchronization not needed (drift: %lds)\n"), drift);
      return true;
    }
  }

  // set the stove clock to the local time

  char cmd[sizeof("SET TIME YYYY-MM-DD HH:MM:SS")];
  snprintf_P(cmd, sizeof(cmd), PSTR("SET TIME %04d-%02d-%02d %02d:%02d:%02d"), tmInfo.tm_year + 1900, tmInfo.tm_mon + 1, tmInfo.tm_mday, tmInfo.tm_hour, tmInfo.tm_min, tmInfo.tm_sec);

  JsonDocument json;
  bool res = executePalaCmd(cmd, json, true);

  LOG_SERIAL_PRINTF_P(PSTR("Stove clock synchronization %s: %s\n"), res ? "done" : "failed", cmd + 9);

  return res;
}

void WPalaControl::udpRequestHandler(WiFiUDP &udpServer)
{

  int packetSize = udpServer.parsePacket();
  if (packetSize <= 0)
    return;

  String strData;
  JsonDocument json;

  strData.reserve(packetSize + 1);

  // while udpServer.read() do not return -1, get returned value and add it to strData
  int bufferByte;
  while ((bufferByte = udpServer.read()) >= 0)
    strData += (char)bufferByte;

  // process request
  bool success;
  if (strData.endsWith(F("bridge?")))
  {
    success = executePalaCmd(F("GET STDT"), json);
    json["INFO"]["CMD"] = F("DISCOVERY");
  }
  else if (strData.endsWith(F("bridge?GET ALLS")))
    success = executePalaCmd(F("GET ALLS"), json);
  else
    return; // unknown request: no answer

  // stove did not answer: stay silent
  if (!success)
    return;

  // answer to the requester
  udpServer.beginPacket(udpServer.remoteIP(), udpServer.remotePort());
  serializeJson(json, udpServer);
  udpServer.endPacket();
}

//------------------------------------------
// Used to initialize configuration properties to default values
void WPalaControl::setConfigDefaultValues()
{
  _ha.protocol = HaProtocol::Disabled;
  _ha.hostname[0] = 0;
  _ha.uploadPeriod = 60;

  _ha.mqtt.type = HaMqttType::GenericJson;
  _ha.mqtt.port = 1883;
  _ha.mqtt.username[0] = 0;
  _ha.mqtt.password[0] = 0;
  strcpy_P(_ha.mqtt.generic.baseTopic, PSTR("$model$"));
  _ha.mqtt.hassDiscoveryEnabled = true;
  strcpy_P(_ha.mqtt.hassDiscoveryPrefix, PSTR("homeassistant"));

  _stoveTimeSync = false;
  _fineSetPoint = false;

  _chronoSource = ChronoSource::Stove;
  _chrono.setDefaultValues();
}

//------------------------------------------
// Parse JSON object into configuration properties
bool WPalaControl::parseConfigJSON(JsonVariant json, bool fromWebPage /* = false */)
{
  // Home Automation common
  parseField(json[F("haproto")], _ha.protocol);
  parseField(json[F("hahost")], _ha.hostname);
  parseField(json[F("haupperiod")], _ha.uploadPeriod);

  // HA MQTT
  parseField(json[F("hamtype")], _ha.mqtt.type);
  parseField(json[F("hamport")], _ha.mqtt.port);
  parseField(json[F("hamu")], _ha.mqtt.username);
  parseSecret(json[F("hamp")], _ha.mqtt.password, fromWebPage);
  parseField(json[F("hamgbt")], _ha.mqtt.generic.baseTopic);
  parseField(json[F("hamhassde")], _ha.mqtt.hassDiscoveryEnabled);
  parseField(json[F("hamhassdp")], _ha.mqtt.hassDiscoveryPrefix);

  // Stove
  parseField(json[F("tsync")], _stoveTimeSync);
  // TODO remove in June 2027: hamhassfsp is the former Home Assistant only option (moved to finesp in December 2026),
  // read here so configurations saved before keep their value until they are saved again
  parseField(json[F("hamhassfsp")], _fineSetPoint);
  parseField(json[F("finesp")], _fineSetPoint);

  // WPalaControl chrono
  // chrono running the stove (chrsrc, 0: the stove chrono, 1: the WPalaControl chrono), and the WPalaControl chrono settings (chr)
  WPalaControlChrono chronoBefore = _chrono;
  ChronoSource sourceBefore = _chronoSource;
  JsonVariant chrsrc = json[F("chrsrc")];
  if (!chrsrc.isNull())
  {
    if (!chrsrc.is<uint8_t>() || chrsrc.as<uint8_t>() > (uint8_t)ChronoSource::WPalaControl)
      return false;
    _chronoSource = (ChronoSource)chrsrc.as<uint8_t>();
  }
  if (!json[F("chr")].isNull() && !_chrono.parseJSON(json[F("chr")]))
    return false;
  // configuration saved or restored: a change of the slot in progress is applied at the next loop (as with "Save & apply")
  if (chronoChangedNow(chronoBefore, sourceBefore))
  {
    _chronoSlotStart = CHRONO_NOT_RUNNING;
    _chronoLastRunMillis = millis() - 10000;
  }

  return true;
}

//------------------------------------------
// Disable protocols with missing required fields
void WPalaControl::validateConfig()
{
  if (_ha.protocol == HaProtocol::Mqtt)
    if (!_ha.hostname[0] || !_ha.mqtt.generic.baseTopic[0])
      _ha.protocol = HaProtocol::Disabled;
}

//------------------------------------------
// Generate JSON from configuration properties
void WPalaControl::fillConfigJSON(JsonVariant json, bool forSaveFile /* = false */)
{
  // Home Automation common
  json[F("haproto")] = _ha.protocol;
  json[F("hahost")] = _ha.hostname;
  json[F("haupperiod")] = _ha.uploadPeriod;

  // HA MQTT
  json[F("hamtype")] = _ha.mqtt.type;
  json[F("hamport")] = _ha.mqtt.port;
  json[F("hamu")] = _ha.mqtt.username;
  fillSecret(json, F("hamp"), _ha.mqtt.password, forSaveFile);

  json[F("hamgbt")] = _ha.mqtt.generic.baseTopic;

  json[F("hamhassde")] = _ha.mqtt.hassDiscoveryEnabled;
  json[F("hamhassdp")] = _ha.mqtt.hassDiscoveryPrefix;

  // Stove
  json[F("tsync")] = _stoveTimeSync;
  json[F("finesp")] = _fineSetPoint;

  // WPalaControl chrono
  json[F("chrsrc")] = (uint8_t)_chronoSource;
  _chrono.fillJSON(json[F("chr")].to<JsonObject>());

  // web page only: tell if the stove supports 0.2° setpoint (FLUID == 0)
  if (!forSaveFile)
  {
    Palazzetti::StaticData staticData;
    json[F("finespcap")] = (_Pala.isInitialized() && _Pala.getStaticData(staticData) == Palazzetti::CommandResult::OK && staticData.FLUID == 0);
  }
}

//------------------------------------------
// Generate JSON of application status
void WPalaControl::fillStatusJSON(JsonVariant json)
{
  // Home automation connection status
  if (_ha.protocol == HaProtocol::Mqtt)
  {
    json[F("hamqttstatus")] = _mqttMan.getStateString();

    // empty when not connected or before the end of the first publish session (status is published at its start)
    if (_mqttMan.state() == MQTT_CONNECTED && _haSendResult >= 0)
      json[F("hamqttlastpublish")] = (_haSendResult ? F("OK") : F("Failed"));
    else
      json[F("hamqttlastpublish")] = "";

    // MQTT connection count and last disconnection reason (for debug and statistic)
    _mqttMan.fillStatusJSON(json);
  }

  static const char *const clockNames[] = {"none", "ntp", "wpalacontrol", "stove"};
  json[F("clocksrc")] = clockNames[(uint8_t)clockSource()];
  // current minute of the week of that clock (Monday 00:00 = 0), -1 unknown: "today" and the time line of the WPalaControl chrono
  json[F("clockmow")] = clockMinuteOfWeek();

  // WPalaControl chrono state (see ChronoState)
  static const char *const chronoStateNames[] = {"off", "paused", "gap", "slot"};
  json[F("chrst")] = chronoStateNames[(uint8_t)chronoState()];

  // Timer: {"a": "on" | "off", "left": seconds, "end": minute of the week it ends (-1 time unknown)} while it runs, null otherwise
  if (_timerAction != ChronoSwitch::None)
  {
    JsonObject tmr = json[F("tmr")].to<JsonObject>();
    tmr[F("a")] = _timerAction == ChronoSwitch::On ? F("on") : F("off");
    unsigned long elapsed = millis() - _timerStartMillis;
    tmr[F("left")] = elapsed >= _timerDurationMillis ? 0 : (_timerDurationMillis - elapsed + 999) / 1000;
    tmr[F("end")] = timerEndMinuteOfWeek();
  }
  else
    json[F("tmr")] = nullptr;
}

//------------------------------------------
// code to execute during initialization and reinitialization of the app
bool WPalaControl::appInit(bool reInit /* = false */)
{
  // Stop UdpServer
  _udpServer.stop();

  // (re)start MQTT (only stopped if MQTT is not used)
  _mqttMan.begin(_ha.protocol == HaProtocol::Mqtt, _ha.hostname, _ha.mqtt.port, _ha.mqtt.username, _ha.mqtt.password, _ha.mqtt.generic.baseTopic,
                 [this](bool firstConnection)
                 { mqttConnectedCallback(firstConnection); },
                 [this](char *topic, uint8_t *payload, unsigned int length)
                 { mqttMessageCallback(topic, payload, length); },
                 [this]()
                 { mqttDisconnectedCallback(); });

  LOG_SERIAL_PRINT(F("Connecting to Stove..."));

  // open the serial port connected to the stove once, at boot: it stays open across reinitializations
  if (!reInit)
  {
#ifdef ESP8266
    LOG_SERIAL.flush();
    PALA_SERIAL.begin(Palazzetti::BAUDRATE);
    PALA_SERIAL.pins(15, 13); // swap ESP8266 pins to alternative positions (D7(GPIO13)(RX)/D8(GPIO15)(TX))
    pinMode(1, INPUT);
#else
    PALA_SERIAL.begin(Palazzetti::BAUDRATE, SERIAL_8N1, 23, 5); // set ESP32 pins to match hat position (IO23(RX)/IO5(TX))
#endif
  }

  Palazzetti::CommandResult cmdRes;
  cmdRes = _Pala.initialize(PALA_SERIAL);

  if (cmdRes == Palazzetti::CommandResult::OK)
  {
    LOG_SERIAL_PRINTLN(F("Stove connected"));
    char SN[28];
    _Pala.getSN(&SN);
    LOG_SERIAL_PRINTF_P(PSTR("Stove Serial Number: %s\n"), SN);
  }
  else
    LOG_SERIAL_PRINTLN(F("Stove connection failed"));

  if (cmdRes == Palazzetti::CommandResult::OK)
    publishTick(); // if configuration changed, publish immediately

  // restart the publish period
  _lastPublishMillis = millis();

  // publish update information (init and reinit) and restart the daily period
  _mqttUpdate.request();

  // synchronize the stove clock as soon as possible (boot, or the option just enabled)
  _stoveTimeSyncInterval = 0;

  // WPalaControl chrono running the stove: the stove chrono is switched off (boot, configuration saved or restored)
  _stoveChronoOffPending = _chronoSource == ChronoSource::WPalaControl;
  _stoveChronoOffLastTryMillis = millis() - 30000UL; // tried at once

  // Start UDP Server
  _udpServer.begin(54549);

  return cmdRes == Palazzetti::CommandResult::OK;
}

//------------------------------------------
// code to register web request answer to the web server
void WPalaControl::appInitWebServer(WebServer &server)
{
  // Handle HTTP GET requests
  server.on(F("/cgi-bin/sendmsg.lua"), HTTP_GET, [this, &server]()
            {
    String cmd;

    if (server.hasArg(F("cmd")))
      cmd = server.arg(F("cmd"));

    // WPalaControl specific command
    if (cmd.startsWith(F("BKP PARM ")))
    {
      String strFileType(cmd.substring(9));

      if (strFileType != F("CSV") && strFileType != F("JSON"))
      {
        String ret(F("{\"INFO\":{\"CMD\":\"BKP PARM\",\"MSG\":\"Incorrect File Type\"},\"SUCCESS\":false,\"DATA\":{\"NODATA\":true}}"));
        SERVER_KEEPALIVE_FALSE()
        server.send(200, F("application/json"), ret);
        return;
      }

      uint8_t params[0x6A];
      Palazzetti::CommandResult cmdRes = _Pala.getAllParameters(&params);

      if (cmdRes != Palazzetti::CommandResult::OK)
      {
        SERVER_KEEPALIVE_FALSE()
        server.send(200, F("application/json"), F("{\"INFO\":{\"CMD\":\"BKP PARM\",\"MSG\":\"Stove communication failed\",\"RSP\":\"TIMEOUT\"},\"SUCCESS\":false,\"DATA\":{\"NODATA\":true}}"));
        return;
      }

      if (strFileType == F("CSV"))
      {
        String toReturn;
        char line[10];
        toReturn.reserve(965); // Header + 106 lines with worst-case index/value width (3+1+3+2)
        toReturn += F("PARM;VALUE\r\n");

        for (uint8_t i = 0; i < 0x6A; i++)
        {
          snprintf(line, sizeof(line), "%d;%d\r\n", i, params[i]);
          toReturn += line;
        }

        SERVER_KEEPALIVE_FALSE()
        server.sendHeader(F("Content-Disposition"), F("attachment; filename=\"PARM.csv\""));
        server.send(200, F("text/csv"), toReturn);
      }
      else
      {
        JsonDocument json;
        JsonArray PARM = json[F("PARM")].to<JsonArray>();
        for (uint8_t i = 0; i < 0x6A; i++)
          PARM.add(params[i]);

        SERVER_KEEPALIVE_FALSE()
        server.sendHeader(F("Content-Disposition"), F("attachment; filename=\"PARM.json\""));
        server.setContentLength(measureJson(json));
        server.send(200, F("application/json"), "");
        { auto client = server.client(); serializeJson(json, client); }
      }

      return;
    }

    // WPalaControl specific command
    if (cmd.startsWith(F("BKP HPAR ")))
    {
      String strFileType(cmd.substring(9));

      if (strFileType != F("CSV") && strFileType != F("JSON"))
      {
        String ret(F("{\"INFO\":{\"CMD\":\"BKP HPAR\",\"MSG\":\"Incorrect File Type\"},\"SUCCESS\":false,\"DATA\":{\"NODATA\":true}}"));
        SERVER_KEEPALIVE_FALSE()
        server.send(200, F("application/json"), ret);
        return;
      }

      uint16_t hiddenParams[0x6F];
      Palazzetti::CommandResult cmdRes = _Pala.getAllHiddenParameters(&hiddenParams);

      if (cmdRes != Palazzetti::CommandResult::OK)
      {
        SERVER_KEEPALIVE_FALSE()
        server.send(200, F("application/json"), F("{\"INFO\":{\"CMD\":\"BKP HPAR\",\"MSG\":\"Stove communication failed\",\"RSP\":\"TIMEOUT\"},\"SUCCESS\":false,\"DATA\":{\"NODATA\":true}}"));
        return;
      }

      if (strFileType == F("CSV"))
      {
        String toReturn;
        char line[12];
        toReturn.reserve(1232); // Header + 111 lines with worst-case index/value width (3+1+5+2)
        toReturn += F("HPAR;VALUE\r\n");

        for (uint8_t i = 0; i < 0x6F; i++)
        {
          snprintf(line, sizeof(line), "%d;%d\r\n", i, hiddenParams[i]);
          toReturn += line;
        }

        SERVER_KEEPALIVE_FALSE()
        server.sendHeader(F("Content-Disposition"), F("attachment; filename=\"HPAR.csv\""));
        server.send(200, F("text/csv"), toReturn);
      }
      else
      {
        JsonDocument json;
        JsonArray HPAR = json[F("HPAR")].to<JsonArray>();
        for (uint8_t i = 0; i < 0x6F; i++)
          HPAR.add(hiddenParams[i]);

        SERVER_KEEPALIVE_FALSE()
        server.sendHeader(F("Content-Disposition"), F("attachment; filename=\"HPAR.json\""));
        server.setContentLength(measureJson(json));
        server.send(200, F("application/json"), "");
        { auto client = server.client(); serializeJson(json, client); }
      }

      return;
    }

    JsonDocument json;

    // Other commands processed using normal Palazzetti logic.
    // A command changing the stove (SET, CMD) is published: other web pages (SSE) and Home Automation see the change right away
    executePalaCmd(cmd, json, cmd.startsWith(F("SET ")) || cmd.startsWith(F("CMD ")));

    // send response
    SERVER_KEEPALIVE_FALSE()
    server.setContentLength(measureJson(json));
    server.send(200, F("application/json"), "");
    { auto client = server.client(); serializeJson(json, client); } });

  // Handle HTTP POST requests (Body contains a JSON)
  server.on(
      F("/cgi-bin/sendmsg.lua"), HTTP_POST, [this, &server]()
      {
        String cmd;
        JsonDocument json;

        DeserializationError error = deserializeJson(json, server.arg(F("plain")));

        if (!error && !json[F("command")].isNull())
          cmd = json[F("command")].as<String>();

        // process cmd (a command changing the stove is published, as for GET requests)
        executePalaCmd(cmd, json, cmd.startsWith(F("SET ")) || cmd.startsWith(F("CMD ")));

        // send response
        SERVER_KEEPALIVE_FALSE()
        server.setContentLength(measureJson(json));
        server.send(200, F("application/json"), "");
        { auto client = server.client(); serializeJson(json, client); } });

  // Chrono: {"chrsrc":0|1,"chr":{...}}, both optional: chrono running the stove
  // (0: the stove chrono, 1: the WPalaControl chrono) and the WPalaControl chrono settings (see WPalaControlChrono::parseJSON, only the keys present are changed);
  // saved without restarting the application, nothing changed when a value is invalid
  server.on(F("/chrono"), HTTP_POST, [this, &server]()
            {
    SERVER_KEEPALIVE_FALSE()
    JsonDocument json;
    if (deserializeJson(json, server.arg(F("plain"))))
    {
      server.send(400, F("text/html"), F("Malformed JSON"));
      return;
    }

    JsonVariant chrsrc = json[F("chrsrc")], chr = json[F("chr")];
    if ((!chrsrc.isNull() && (!chrsrc.is<uint8_t>() || chrsrc.as<uint8_t>() > (uint8_t)ChronoSource::WPalaControl)) || (chrsrc.isNull() && chr.isNull()))
    {
      server.send(400, F("text/html"), F("Invalid chrono"));
      return;
    }
    WPalaControlChrono before = _chrono;
    ChronoSource sourceBefore = _chronoSource;
    if (!chr.isNull() && !_chrono.parseJSON(chr))
    {
      server.send(400, F("text/html"), F("Invalid chrono"));
      return;
    }
    parseField(chrsrc, _chronoSource);
    if (!saveConfig())
    {
      _chrono = before;
      _chronoSource = sourceBefore;
      server.send(500, F("text/html"), F("Chrono hasn't been saved"));
      return;
    }
    _stoveChronoOffPending = _chronoSource == ChronoSource::WPalaControl;
    _stoveChronoOffLastTryMillis = millis() - 30000UL; // tried at once
    // "Save & apply": the slot in progress is applied again when it changed (a change elsewhere in the week leaves the stove
    // as it is)
    if (chronoChangedNow(before, sourceBefore))
      chronoRestart();

    server.send(200, F("application/json"), F("{}")); });

  // Timer: {"action":"on"|"off","minutes":1..1440} switches the stove once after that delay (replaces the one running),
  // {"cancel":true} cancels it; answers the status (see fillStatusJSON, "tmr")
  server.on(F("/timer"), HTTP_POST, [this, &server]()
            {
    SERVER_KEEPALIVE_FALSE()
    JsonDocument json;
    if (deserializeJson(json, server.arg(F("plain"))))
    {
      server.send(400, F("text/html"), F("Malformed JSON"));
      return;
    }

    if (json[F("cancel")].as<bool>())
      timerCancel();
    else
    {
      const char *action = json[F("action")] | "";
      uint16_t minutes = json[F("minutes")] | 0;
      bool on = !strcmp_P(action, PSTR("on"));
      if ((!on && strcmp_P(action, PSTR("off"))) || minutes < 1 || minutes > 1440)
      {
        server.send(400, F("text/html"), F("Invalid timer"));
        return;
      }
      timerStart(on ? ChronoSwitch::On : ChronoSwitch::Off, minutes);
    }

    json.clear();
    fillStatusJSON(json);
    server.setContentLength(measureJson(json));
    server.send(200, F("application/json"), "");
    { auto client = server.client(); serializeJson(json, client); } });

  // Palazzetti API is used by clients without authentication
  allowAnonymous(F("/cgi-bin/sendmsg.lua"));

  // register EventSource
  _sse.init(getAppIdChar(), server);
}

//------------------------------------------
// Run for timer
void WPalaControl::appRun()
{
  if (_mqttMan.enabled())
  {
    _mqttMan.loop();

    // publish Home Assistant discovery data when requested, then force publishTick
    if (_mqttHassDiscovery.needPublish() && mqttPublishHassDiscovery())
    {
      _mqttHassDiscovery.published();
      _needPublish = true;
    }

    // publish update information when requested and once a day
    _mqttUpdate.run(_mqttMan);
  }

  // check the stove clock once NTP and the stove communication are both initialized, then every hour (retried every minute on failure)
  // (if the stove was not connected at boot, the communication is initialized later by publishTick)
  if (_stoveTimeSync && TimeManager::isNtpSynchronized() && _Pala.isInitialized() && millis() - _lastStoveTimeSyncMillis >= _stoveTimeSyncInterval)
  {
    _stoveTimeSyncInterval = stoveTimeSync() ? 3600000UL : 60000UL;
    _lastStoveTimeSyncMillis = millis();
  }

  // clock source
  clockRun();

  // stove chrono switched off after the WPalaControl chrono was chosen, as soon as the stove communication is initialized
  // (tried again every 30 seconds until done)
  if (_stoveChronoOffPending && _Pala.isInitialized() && millis() - _stoveChronoOffLastTryMillis >= 30000UL)
    switchStoveChronoOff();

  // Timer
  timerRun();

  // WPalaControl chrono evaluated every 10 seconds (also when it doesn't run the stove: its state is then "not running")
  if (millis() - _chronoLastRunMillis >= 10000)
  {
    _chronoLastRunMillis = millis();
    chronoRun();
  }

  // request a publish every uploadPeriod seconds (60 s when Home Automation is disabled)
  const unsigned long publishPeriod = (_ha.protocol == HaProtocol::Mqtt ? _ha.uploadPeriod : 60) * 1000UL;
  if (millis() - _lastPublishMillis >= publishPeriod)
  {
    _lastPublishMillis += publishPeriod;
    _needPublish = true;
  }

  if (_needPublish)
  {
    _needPublish = false;
    publishTick();
  }

  // Handle UDP requests
  udpRequestHandler(_udpServer);
}

//------------------------------------------
// Constructor
WPalaControl::WPalaControl() : Application(CustomApp)
{
  // TX pin is pulled down and so block the stove bus by default...
  // set TX PIN to OUTPUT HIGH to unlock bus during WiFi connection
#ifdef ESP8266
  pinMode(15, OUTPUT);
  digitalWrite(15, HIGH);
#else
  pinMode(5, OUTPUT);
  digitalWrite(5, HIGH);
#endif
}
