#include "Application.h"
#include "WebAuth.h"
#include "WifiMan.h"

Application *Application::_applicationList[AppCount] = {nullptr};

void Application::HassDiscoveryCtx::publishEntity(JsonDocument &json, const __FlashStringHelper *type, const __FlashStringHelper *uniqueIdSuffix, bool withStandardAvail)
{
  static const __FlashStringHelper *standardAvailabilityJSON = F("{\"topic\":\"~/connected\",\"value_template\":\"{{ iif((value | int(0)) > 0, 'online', 'offline') }}\"}");

  String uniqueId = uniqueIdPrefix + '_' + uniqueIdSuffix;

  // prepare topic: <hassDiscoveryPrefix>/<type>/<uniqueId>/config
  String topic;
  topic.reserve(strlen(hassDiscoveryPrefix) + strlen_P((PGM_P)type) + uniqueId.length() + 9); // 9 = "/" + "/" + "/config"
  topic += hassDiscoveryPrefix;
  topic += '/';
  topic += type;
  topic += '/';
  topic += uniqueId;
  topic += F("/config");

  // complete payload with common fields
  json["~"] = mqttMan.getBaseTopic();
  if (withStandardAvail)
    json[F("availability")] = serialized(availabilityJSON ? availabilityJSON : standardAvailabilityJSON);
  json[F("device")] = serialized(device);
  json[F("unique_id")] = uniqueId;

  // publish to MQTT
  mqttMan.publish(topic.c_str(), json, true);
}

void Application::mqttPublishHassMqttEntities(HassDiscoveryCtx &ctx)
{
  // built field by field (no JSON parsing): no ArduinoJson deserializer code in this file
  JsonDocument json;

  // MQTT connection counter
  json[F("default_entity_id")] = F("sensor." CUSTOM_APP_MODEL "_mqtt_connect_count");
  json[F("entity_category")] = F("diagnostic");
  json[F("icon")] = F("mdi:counter");
  json[F("name")] = F("MQTT Connect Count");
  json[F("object_id")] = F(CUSTOM_APP_MODEL "_mqtt_connect_count");
  json[F("state_topic")] = F("~/App");
  json[F("value_template")] = F("{{ value_json.mqttconnectcount }}");
  ctx.publishEntity(json, F("sensor"), F("MqttConnectCount"));

  // MQTT last disconnection reason
  json.clear();
  json[F("default_entity_id")] = F("sensor." CUSTOM_APP_MODEL "_mqtt_disco_reason");
  json[F("entity_category")] = F("diagnostic");
  json[F("icon")] = F("mdi:access-point-remove");
  json[F("name")] = F("MQTT Last Disconnection Reason");
  json[F("object_id")] = F(CUSTOM_APP_MODEL "_mqtt_disco_reason");
  json[F("state_topic")] = F("~/App");
  json[F("value_template")] = F("{% set r={0:'No disconnection',-4:'Connection timeout',-3:'Connection lost',-2:'Connect failed',-1:'Disconnected',1:'Bad protocol',2:'Bad client ID',3:'Server unavailable',4:'Bad credentials',5:'Unauthorized'} %}"
                                "{{ r.get(value_json.mqttdiscoreason|int,'Unknown') }}");
  ctx.publishEntity(json, F("sensor"), F("MqttDiscoReason"));
}

void Application::MqttUpdate::subscribe(MQTTMan &mqttMan)
{
  String topic(mqttMan.getBaseTopic());
  topic += F("/update/install");
  mqttMan.subscribe(topic.c_str());

  // To be removed at 2027-06-12: clean retained message on base topic (used in early versions)
  mqttMan.publish(mqttMan.getBaseTopic(), "", true);
}

bool Application::MqttUpdate::handleMessage(MQTTMan &mqttMan, const char *topic, const uint8_t *payload, unsigned int length)
{
  // topic must be exactly <baseTopic>/update/install
  const char *baseTopic = mqttMan.getBaseTopic();
  const size_t baseTopicLen = strlen(baseTopic);
  if (strncmp(topic, baseTopic, baseTopicLen) != 0 || strcmp_P(topic + baseTopicLen, PSTR("/update/install")) != 0)
    return false;

  String version;
  String retMsg;
  unsigned long lastProgressPublish = 0;

  // result topic is topic without the last 8 characters ("/install")
  String resTopic(topic);
  resTopic.remove(resTopic.length() - 8);

  if (length > 10)
    retMsg = F("Version is too long");
  else
  {
    // convert payload to String
    version.concat((char *)payload, length);

    // publish the progress at most every 500ms
    SystemState::shouldReboot = updateFirmware(version.c_str(), retMsg,
                                               [&mqttMan, &resTopic, &lastProgressPublish](size_t progress, size_t total)
                                               {
                                                 if (millis() - lastProgressPublish < 500)
                                                   return;
                                                 lastProgressPublish = millis();

                                                 uint8_t percent = (progress * 100) / total;
                                                 LOG_SERIAL_PRINTF_P(PSTR("Progress: %d%%\n"), percent);
                                                 String payload = String(F("{\"update_percentage\":")) + percent + '}';
                                                 mqttMan.publish(resTopic.c_str(), payload.c_str(), true);
                                               });
  }

  if (SystemState::shouldReboot)
    retMsg = F("{\"update_percentage\":null,\"in_progress\":true}");
  else
  {
    LOG_SERIAL_PRINTF_P(PSTR("Update failed: %s\n"), retMsg.c_str());
    retMsg = F("{\"in_progress\":false}");

    // publish the update information again
    _needPublish = true;
  }

  // publish result
  mqttMan.publish(resTopic.c_str(), retMsg.c_str(), true);
  return true;
}

void Application::MqttUpdate::request()
{
  _needPublish = true;
  _lastPublishMillis = millis();
}

void Application::MqttUpdate::run(MQTTMan &mqttMan)
{
  // request a publish once a day
  if (millis() - _lastPublishMillis >= 86400000UL)
  {
    _lastPublishMillis += 86400000UL;
    _needPublish = true;
  }

  if (_needPublish && mqttPublishUpdate(mqttMan))
    _needPublish = false;
}

void Application::MqttHassDiscovery::subscribe(MQTTMan &mqttMan, bool hassDiscoveryEnabled, const char *hassDiscoveryPrefix)
{
  _enabled = hassDiscoveryEnabled;
  _prefix = hassDiscoveryPrefix;
  if (!_enabled)
    return;

  String topic(_prefix);
  topic += F("/status");
  mqttMan.subscribe(topic.c_str());

  _needPublish = true;
}

bool Application::MqttHassDiscovery::handleMessage(const char *topic, const uint8_t *payload, unsigned int length)
{
  if (!_enabled)
    return false;

  const size_t prefixLen = strlen(_prefix);
  if (strncmp(topic, _prefix, prefixLen) != 0 || strcmp_P(topic + prefixLen, PSTR("/status")) != 0 ||
      length != 6 || memcmp_P(payload, PSTR("online"), 6) != 0)
    return false;

  LOG_SERIAL_PRINTLN(F("Home Assistant online: publish discovery and states"));
  _needPublish = true;
  return true;
}

void Application::MqttHassDiscovery::request()
{
  _needPublish = true;
}

bool Application::MqttHassDiscovery::needPublish() const
{
  return _enabled && _needPublish;
}

void Application::MqttHassDiscovery::published()
{
  _needPublish = false;
}

Application::Application(AppId appId) : _appId(appId)
{
  _applicationList[_appId] = this;
}

char Application::getAppIdChar()
{
  return '0' + _appId;
}

const __FlashStringHelper *Application::getAppIdName()
{
  if (_appId == CoreApp)
    return F("Core");

  if (_appId == WifiManApp)
    return F("WiFi");

  return F(CUSTOM_APP_MODEL);
}

const __FlashStringHelper *Application::getMqttTopicSuffix()
{
  if (_appId == CoreApp)
    return F("/Core");

  if (_appId == WifiManApp)
    return F("/WiFi");

  return F("/App");
}

void Application::getConfigPath(char (&path)[32])
{
  snprintf_P(path, sizeof(path), PSTR("/%s.json"), (const char *)getAppIdName());
}

bool Application::saveConfig()
{
  char configPath[32];
  getConfigPath(configPath);
  File configFile = LittleFS.open(configPath, "w");
  if (!configFile)
  {
    LOG_SERIAL_PRINTLN(F("Failed to open config file for writing"));
    return false;
  }

  JsonDocument json;
  fillConfigJSON(json, true);
  serializeJson(json, configFile);
  configFile.close();
  return true;
}

bool Application::loadConfig()
{
  bool result = true; // missing file is not an error: default values are already set
  char configPath[32];
  getConfigPath(configPath);
  File configFile = LittleFS.open(configPath, "r");
  if (configFile)
  {
    JsonDocument json;

    DeserializationError deserializeJsonError = deserializeJson(json, configFile);

    // if deserialization failed, then log error and save current config (default values)
    if (deserializeJsonError)
    {
      LOG_SERIAL_PRINTF_P(PSTR("deserializeJson() failed : %s\n"), deserializeJsonError.c_str());
      saveConfig();
      result = false;
    }
    else
    { // otherwise pass it to application
      result = parseConfigJSON(json);
      validateConfig();
    }
    configFile.close();
  }

  return result;
}

void Application::allowAnonymous(const __FlashStringHelper *uri)
{
  WebAuth::allowAnonymous(uri);
}

void Application::deleteAllConfig()
{
  char configPath[32];
  for (Application *app : _applicationList)
  {
    if (!app)
      continue;
    app->getConfigPath(configPath);
    if (LittleFS.exists(configPath))
      LittleFS.remove(configPath);
  }
}

// Fills one section per application (named after getAppIdName()) with its saved configuration
// WiFi configuration is never included
void Application::fillBackupJSON(JsonVariant json)
{
  for (Application *app : _applicationList)
  {
    if (!app || app->_appId == WifiManApp)
      continue;
    app->fillConfigJSON(json[app->getAppIdName()].to<JsonObject>(), true);
  }
}

// Restores configuration from a backup produced by fillBackupJSON and saves it
// Only sections present in the backup are restored, WiFi configuration is never touched
// On failure, nothing is saved and running configuration is reloaded from files
bool Application::restoreBackupJSON(JsonVariant json, String &errMsg)
{
  // check structure first: each present section must be an object
  bool found = false;
  for (Application *app : _applicationList)
  {
    if (!app || app->_appId == WifiManApp)
      continue;
    JsonVariant section = json[app->getAppIdName()];
    if (section.isNull())
      continue;
    if (!section.is<JsonObject>())
    {
      errMsg = F("Invalid section: ");
      errMsg += app->getAppIdName();
      return false;
    }
    found = true;
  }
  if (!found)
  {
    errMsg = F("No configuration found in file");
    return false;
  }

  // apply each section on top of default values (so that restored config matches the backup)
  bool ok = true;
  for (Application *app : _applicationList)
  {
    if (!app || app->_appId == WifiManApp)
      continue;
    JsonVariant section = json[app->getAppIdName()];
    if (!section.is<JsonObject>())
      continue;
    app->setConfigDefaultValues();
    if (!app->parseConfigJSON(section))
    {
      errMsg = F("Invalid configuration: ");
      errMsg += app->getAppIdName();
      ok = false;
      break;
    }
    app->validateConfig();
  }

  // save restored sections
  for (Application *app : _applicationList)
  {
    if (!ok)
      break;
    if (!app || app->_appId == WifiManApp)
      continue;
    if (json[app->getAppIdName()].is<JsonObject>() && !app->saveConfig())
    {
      errMsg = F("Configuration hasn't been saved: ");
      errMsg += app->getAppIdName();
      ok = false;
    }
  }

  // on failure, reload running configuration from files
  if (!ok)
  {
    for (Application *app : _applicationList)
    {
      if (!app || app->_appId == WifiManApp)
        continue;
      app->setConfigDefaultValues();
      app->loadConfig();
    }
  }

  return ok;
}

// Writes a secret field: real value when saving to file, predefined placeholder when sending to web page
void Application::fillSecret(JsonVariant json, const __FlashStringHelper *key, const char *value, bool forSaveFile)
{
  if (forSaveFile)
    json[key] = value;
  else
    json[key] = (const __FlashStringHelper *)predefPassword;
}

void Application::parseIPField(JsonVariant jv, uint32_t &dest)
{
  if (jv.is<const char *>())
  {
    IPAddress ip;
    if (ip.fromString(jv.as<const char *>()))
      dest = ip;
    else
      dest = 0;
  }
}

bool Application::getLatestUpdateInfo(char *version, char *title /* = nullptr */, char *releaseDate /* = nullptr */, char *summary /* = nullptr */)
{
  if (version)
    version[0] = '\0';
  if (title)
    title[0] = '\0';
  if (releaseDate)
    releaseDate[0] = '\0';
  if (summary)
    summary[0] = '\0';

  WiFiClientSecure clientSecure;
  HTTPClient http;

  clientSecure.setInsecure();
  http.begin(clientSecure, String(F("https://api.github.com/repos/" CUSTOM_APP_MANUFACTURER "/" CUSTOM_APP_MODEL "/releases/latest")));

#ifdef ESP8266
  ESP.wdtFeed(); // fresh 6 s window before TLS handshake
#endif
  int httpCode = http.GET();

#ifdef ESP8266
  ESP.wdtFeed(); // reset before parse phase
#endif

  // check for http error
  if (httpCode != 200)
  {
    http.end();
    return false;
  }

  // httpCode is 200, we can continue
  WiFiClient *stream = http.getStreamPtr();

  // We need to parse the JSON response without loading the whole response in memory

  const uint8_t maxKeyLength = 16; // longest key is "\"published_at\":"" => 15 chars
  char keyBuffer[17] = {0};        // Shifting buffer used to find keys
  uint8_t keyLen = 0;              // current length of the key in the buffer (up to maxKeyLength)
  uint8_t treeLevel = 0;           // used to skip unwanted data
  bool inOuterString = false;      // true while the outer loop is inside a JSON string value
  bool prevWasBackslash = false;   // used to detect escaped quotes inside strings

  // readNextChar waits (up to 500ms) briefly for the next byte, allowing the WiFi stack to
  // process incoming TCP segments that haven't arrived yet (fixes premature exit
  // when the receive buffer empties between two TCP segments)
  auto readNextChar = [&](char &c) -> bool
  {
    uint32_t start = millis();
    while (!stream->available())
    {
      if (millis() - start >= 500)
        return false;
      delay(1); // lets the WiFi/lwIP stack process incoming segments
    }
    c = stream->read();
    return true;
  };

  // number of requested keys still to be read
  uint8_t keysToFind = (version ? 1 : 0) + (title ? 1 : 0) + (releaseDate ? 1 : 0) + (summary ? 1 : 0);

  // while there is data to read
  char c;
#ifdef ESP8266
  uint16_t byteCount = 0;
#endif
  while (readNextChar(c))
  {
#ifdef ESP8266
    // a run of slow reads can now stall up to 500 ms each
    if (++byteCount % 32 == 0)
      ESP.wdtFeed();
#endif

    // toggle string mode on unescaped quotes; only count braces/brackets outside strings
    if (c == '"' && !prevWasBackslash)
      inOuterString = !inOuterString;
    prevWasBackslash = !prevWasBackslash && (c == '\\');

    if (!inOuterString)
    {
      if (c == '{' || c == '[')
        treeLevel++;
      else if (c == '}' || c == ']')
        treeLevel--;
    }

    // if we are not at the first treeLevel, skip the character
    // (there is some "name" key in assets that we don't want to parse)
    if (treeLevel > 1)
      continue;

    // if keyBuffer is full, shift it to the left by one character
    if (keyLen == maxKeyLength)
    {
      memmove(keyBuffer, keyBuffer + 1, maxKeyLength - 1);
      keyLen = maxKeyLength - 1;
    }
    // and add the new character at the end
    keyBuffer[keyLen++] = c;
    keyBuffer[keyLen] = '\0';

    if (c != ':')
      continue;

    char *targetPtr = nullptr;
    size_t targetMaxLen = 0;

    // if we found the key "tag_name"
    if (version && keyLen >= 11 && memcmp(keyBuffer + keyLen - 11, "\"tag_name\":", 11) == 0)
    {
      targetPtr = version;
      targetMaxLen = 9;
    }
    // if we found the key "name"
    else if (title && keyLen >= 7 && memcmp(keyBuffer + keyLen - 7, "\"name\":", 7) == 0)
    {
      targetPtr = title;
      targetMaxLen = 63;
    }
    // if we found the key "published_at"
    else if (releaseDate && keyLen >= 15 && memcmp(keyBuffer + keyLen - 15, "\"published_at\":", 15) == 0)
    {
      targetPtr = releaseDate;
      targetMaxLen = 10;
    }
    // if we found the key "body"
    else if (summary && keyLen >= 7 && memcmp(keyBuffer + keyLen - 7, "\"body\":", 7) == 0)
    {
      targetPtr = summary;
      targetMaxLen = 255;
    }

    // if this is not a key we are looking for, continue
    if (!targetPtr)
      continue;

    // otherwise prepare target buffer
    targetPtr[0] = '\0';
    size_t curLen = 0;

    // skip until opening doublequote
    while (readNextChar(c) && c != '"')
      ;

    // for title, skip version prefix up to first space
    if (targetPtr == title)
      while (readNextChar(c) && c != ' ')
        ;

    // read the value
    while (readNextChar(c))
    {

      // endsWithBackslash is used to handle escaped characters in JSON (e.g. \n, \r, \") and avoid stopping at an escaped double quote
      bool endsWithBackslash = (curLen > 0 && targetPtr[curLen - 1] == '\\');

      if (c == '"' && !endsWithBackslash)
        break;

      if (endsWithBackslash)
      {
        if (c == 'n')
          targetPtr[curLen - 1] = '\n';
        else if (c == 'r')
          targetPtr[curLen - 1] = '\r';
        else if (c == '"')
          targetPtr[curLen - 1] = '"';
        else if (c == '\\')
          targetPtr[curLen - 1] = '\\';
      }
      else if (curLen < targetMaxLen)
      {
        targetPtr[curLen++] = c;
        targetPtr[curLen] = '\0';
      }

      // for summary, stop at first section break "\r\n\r\n##"
      if (targetPtr == summary && curLen >= 6 && memcmp(targetPtr + curLen - 6, "\r\n\r\n##", 6) == 0)
      {
        // remove the last 6 characters
        curLen -= 6;
        targetPtr[curLen] = '\0';
        // avoid adding more text in summary
        targetMaxLen = curLen;
      }
    }

    // all requested keys have been read: no need to parse the rest of the response
    if (--keysToFind == 0)
      break;
  }

  http.end();

  return version && version[0] != '\0';
}

void Application::fillLatestUpdateInfoJson(JsonVariant json, bool forWebPage /* = false */)
{
  json[F("installed_version")] = VERSION;

  // Skip fetching update info if device is in AP mode (no internet connectivity)
  if (WiFi.getMode() & WIFI_AP)
  {
    // for the web page only: explain why there is no update info (MQTT payload stays unchanged)
    if (forWebPage)
      json[F("error")] = F("Not available in Access Point mode (no internet access)");
    return;
  }

  char version[10], title[64], releaseDate[11], summary[256];

  if (!getLatestUpdateInfo(version, title, releaseDate, summary))
  {
    if (forWebPage)
      json[F("error")] = F("Unable to get latest release information from GitHub");
  }
  else
  {
    json[F("latest_version")] = version;
    json[F("title")] = title;
    json[F("release_summary")] = summary;

    char releaseUrl[128];
    snprintf_P(releaseUrl, sizeof(releaseUrl), PSTR("https://github.com/" CUSTOM_APP_MANUFACTURER "/" CUSTOM_APP_MODEL "/releases/tag/%s"), version);
    json[F("release_url")] = releaseUrl;

    if (forWebPage)
      json[F("release_date")] = releaseDate;
    else
      json[F("in_progress")] = (Update.isRunning() ? F("true") : F("false"));
  }
}

// Discards any running/partial update and clears the Updater error state
void Application::resetUpdate()
{
  if (Update.isRunning())
  {
#ifdef ESP8266
    Update.end(); // without evenIfRemaining, end() resets the Updater
#else
    Update.abort(); // on ESP32, end() does not reset when an error is already set
#endif
  }
  Update.clearError();
}

// Returns true if version matches "X.Y.Z" (1 to 3 digits per part, max 11 chars)
bool Application::isValidVersion(const char *version)
{
  if (!version)
    return false;

  uint8_t parts = 1;
  uint8_t digits = 0;
  const char *p = version;

  for (; *p; p++)
  {
    if (*p >= '0' && *p <= '9')
    {
      if (++digits > 3)
        return false;
    }
    else if (*p == '.')
    {
      if (digits == 0 || ++parts > 3)
        return false;
      digits = 0;
    }
    else
      return false;
  }

  return parts == 3 && digits > 0;
}

bool Application::updateFirmware(const char *version, String &retMsg, std::function<void(size_t, size_t)> progressCallback /* = nullptr */)
{
  if (!version || !version[0])
  {
    retMsg = F("No version provided");
    return false;
  }

  char latestVersion[10];
  if (strcmp(version, "latest") == 0)
  {
    if (!getLatestUpdateInfo(latestVersion, nullptr, nullptr, nullptr))
    {
      retMsg = F("Failed to get latest version");
      return false;
    }

    version = latestVersion;
  }

  // only accept a strict "X.Y.Z" format
  if (!isValidVersion(version))
  {
    retMsg = F("Invalid version format");
    return false;
  }

  WiFiClientSecure clientSecure;
  clientSecure.setInsecure();

  char fwUrl[200];
#ifdef ESP8266
  snprintf_P(fwUrl, sizeof(fwUrl), PSTR("https://github.com/" CUSTOM_APP_MANUFACTURER "/" CUSTOM_APP_MODEL "/releases/download/%s/" CUSTOM_APP_MODEL ".%s.bin"), version, version);
#else
  snprintf_P(fwUrl, sizeof(fwUrl), PSTR("https://github.com/" CUSTOM_APP_MANUFACTURER "/" CUSTOM_APP_MODEL "/releases/download/%s/" CUSTOM_APP_MODEL ".esp32.%s.bin"), version, version);
#endif

  LOG_SERIAL_PRINTF_P(PSTR("Trying to Update from URL: %s\n"), fwUrl);

  HTTPClient https;
  https.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  https.begin(clientSecure, fwUrl);

#ifdef ESP8266
  ESP.wdtFeed(); // fresh 6 s window before TLS handshake
#endif
  int httpCode = https.GET();

#ifdef ESP8266
  ESP.wdtFeed(); // fresh 6 s window before stream readiness wait
#endif

  if (httpCode != 200)
  {
    https.end();

    char retMsgBuf[48];
    snprintf_P(retMsgBuf, sizeof(retMsgBuf), PSTR("Failed to download file, httpCode: %d"), httpCode);
    retMsg = retMsgBuf;

    LOG_SERIAL_PRINTLN(retMsg);

    return false;
  }

  // starting here we have a valid httpCode (200)

  // get the stream
  WiFiClient *stream = https.getStreamPtr();
  int contentLength = https.getSize();

  const char *fwName = strrchr(fwUrl, '/');
  fwName = fwName ? fwName + 1 : fwUrl;
  LOG_SERIAL_PRINTF_P(PSTR("Update Start: %s (Online Update)\n"), fwName);

  // without a valid size, Update.begin(-1) would fail with a misleading "Not Enough Space"
  if (contentLength <= 0)
  {
    https.end();
    retMsg = F("Invalid firmware size (no Content-Length)");
    LOG_SERIAL_PRINTLN(retMsg);
    return false;
  }

  // discard any leftover update (e.g. aborted upload) so begin() doesn't fail with "already running"
  resetUpdate();

  if (progressCallback)
    Update.onProgress(progressCallback);

  bool began = Update.begin(contentLength);
  if (began)
  {
    // sometime the stream is not yet ready (no data available yet)
    // and writeStream start by a peek which then fail
    // so wait up to 500ms for the first byte to be available
    uint32_t streamWaitStart = millis();
    while (stream->available() == 0 && millis() - streamWaitStart < 500)
      delay(1); // cooperative yield, lets the WiFi/lwIP stack process incoming segments
    Update.writeStream(*stream);

    Update.end();
  }

  // progress callback is global: don't leak it into a later /fw upload
  Update.onProgress(nullptr);

  https.end();

  bool success = began && !Update.hasError();
  if (success)
    LOG_SERIAL_PRINTLN(F("Update successful"));
  else
  {
    if (Update.hasError())
    {
#ifdef ESP8266
      retMsg = Update.getErrorString();
#else
      retMsg = Update.errorString();
#endif
    }
    else
      retMsg = F("Update.begin failed");
    LOG_SERIAL_PRINTF_P(PSTR("Update failed: %s\n"), retMsg.c_str());
    resetUpdate();
  }

  return success;
}

void Application::mqttPublishStatus(MQTTMan &mqttMan)
{
  JsonDocument json;
  String topic;
  topic.reserve(MQTTMan::baseTopicSize + 5); // base topic + suffix

  topic = mqttMan.getBaseTopic();
  topic += getMqttTopicSuffix();
  fillStatusJSON(json);
  mqttMan.publish(topic.c_str(), json, true);
}

void Application::mqttPublishAllStatus(MQTTMan &mqttMan)
{
  for (Application *app : _applicationList)
    if (app)
      app->mqttPublishStatus(mqttMan);
}

bool Application::mqttPublishHassMainDevice(MQTTMan &mqttMan, const char *hassDiscoveryPrefix, String &uniqueIdPrefix, String &device)
{
  if (!mqttMan.connected())
    return false;

  LOG_SERIAL_PRINTLN(F("Publish Home Assistant Discovery data"));

  // unique id prefix: <model>_<mac>
  uniqueIdPrefix = F(CUSTOM_APP_MODEL "_");
  uniqueIdPrefix += WifiMan::getMacAddress();
  uniqueIdPrefix.replace(":", "");

  // device JSON, built as a string (no ArduinoJson): uniqueIdPrefix and hostname never need escaping
  device = F("{"
             "\"configuration_url\":\"http://" CUSTOM_APP_MODEL ".local\","
             "\"manufacturer\":\"" CUSTOM_APP_MANUFACTURER "\","
             "\"model\":\"" CUSTOM_APP_MODEL "\","
             "\"sw_version\":\"" VERSION "\","
             "\"identifiers\":[\"");
  device += uniqueIdPrefix;
  device += F("\"],\"name\":\"");
  device += WiFi.getHostname();
  device += F("\"}");

  // entities of each application
  HassDiscoveryCtx ctx{mqttMan, device, uniqueIdPrefix, hassDiscoveryPrefix};
  for (Application *app : _applicationList)
    if (app)
      app->mqttPublishHassEntities(ctx);

  // MQTT connection entities (connect count and last disconnection reason)
  mqttPublishHassMqttEntities(ctx);

  return true;
}

bool Application::mqttPublishUpdate(MQTTMan &mqttMan)
{
  if (!mqttMan.connected())
    return false;

  JsonDocument updateInfo;
  fillLatestUpdateInfoJson(updateInfo);

  String topic = mqttMan.getBaseTopic();
  topic += F("/update");

  return mqttMan.publish(topic.c_str(), updateInfo, true);
}

void Application::init()
{
  LOG_SERIAL_PRINTF_P(PSTR("Start %s : "), (const char *)getAppIdName());

  setConfigDefaultValues();

  bool result = loadConfig();

  // Execute specific Application Init Code
  result = appInit() && result;

  LOG_SERIAL_PRINTLN(result ? F("OK") : F("FAILED"));
}

void Application::initWebServer(WebServer &server)
{
  char url[16];

  // JSON Status handler
  sprintf_P(url, PSTR("/gs%c"), getAppIdChar());
  server.on(url, HTTP_GET,
            [this, &server]()
            {
              SERVER_KEEPALIVE_FALSE()
              server.sendHeader(F("Cache-Control"), F("no-cache"));
              JsonDocument json;
              fillStatusJSON(json);
              server.setContentLength(measureJson(json));
              server.send(200, F("application/json"), "");
              WiFiClient client = server.client();
              serializeJson(json, client);
            });

  // JSON Config handler
  sprintf_P(url, PSTR("/gc%c"), getAppIdChar());
  server.on(url, HTTP_GET,
            [this, &server]()
            {
              SERVER_KEEPALIVE_FALSE()
              server.sendHeader(F("Cache-Control"), F("no-cache"));
              JsonDocument json;
              fillConfigJSON(json);
              // lets the page warn that saving leaves Recovery Mode
              if (SystemState::recoveryMode)
                json[F("recoverymode")] = true;
              server.setContentLength(measureJson(json));
              server.send(200, F("application/json"), "");
              WiFiClient client = server.client();
              serializeJson(json, client);
            });

  sprintf_P(url, PSTR("/sc%c"), getAppIdChar());
  server.on(url, HTTP_POST,
            [this, &server]()
            {
              // All responses have keep-alive set to false
              SERVER_KEEPALIVE_FALSE()

              // config json are received in POST body (arg("plain"))

              // Deserialize it
              JsonDocument json;
              DeserializationError error = deserializeJson(json, server.arg(F("plain")));
              if (error)
              {
                server.send(400, F("text/html"), F("Malformed JSON"));
                return;
              }

              // Parse it using the application method
              if (!parseConfigJSON(json, true))
              {
                server.send(400, F("text/html"), F("Invalid Configuration"));
                return;
              }
              validateConfig();

              // Save it
              if (!saveConfig())
              {
                server.send(500, F("text/html"), F("Configuration hasn't been saved"));
                return;
              }

              // Everything went fine, Send client answer
              server.send(200);
              _reInit = true;

              // any save leaves Recovery Mode: authentication is back and WifiMan restarts its station
              if (SystemState::recoveryMode)
              {
                SystemState::recoveryMode = false;
                requestReInit(WifiManApp);
              }
            });

  // Execute Specific Application Web Server initialization
  appInitWebServer(server);
}

void Application::run()
{
  if (_reInit)
  {
    LOG_SERIAL_PRINTF_P(PSTR("ReStart %s : "), (const char *)getAppIdName());

    if (appInit(true))
      LOG_SERIAL_PRINTLN(F("OK"));
    else
      LOG_SERIAL_PRINTLN(F("FAILED"));

    _reInit = false;
  }

  appRun();
}