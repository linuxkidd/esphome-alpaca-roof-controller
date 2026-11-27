#include "esphome.h"
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>

void setup_alpaca_api(AsyncWebServer *server, esphome::switch_::Switch *roof_open, esphome::switch_::Switch *roof_close, esphome::cover::Cover *roof_cover) {
  
  // --- GET: Shutter Status ---
  // Notice the updated capture list: [roof_open, roof_close, roof_cover]
  server->on("/api/v1/dome/0/shutterstatus", HTTP_GET, [roof_open, roof_close, roof_cover](AsyncWebServerRequest *request) {
    
    // ASCOM ShutterState: 0=Open, 1=Closed, 2=Opening, 3=Closing, 4=Error
    int shutter_state = 4; // Default to Error / Unknown
    
    // 1. Check if the motors are actively energized
    if (roof_open->state) {
      shutter_state = 2; // Opening
    } 
    else if (roof_close->state) {
      shutter_state = 3; // Closing
    } 
    // 2. If motors are idle, check the physical limits via the cover position
    else if (roof_cover->position == 1.0) {
      shutter_state = 0; // Open
    } 
    else if (roof_cover->position == 0.0) {
      shutter_state = 1; // Closed
    }
    // If motors are off and it's neither fully open nor fully closed, 
    // it will safely remain 4 (Error/Unknown).

    uint32_t client_id = request->hasParam("ClientTransactionID") ? request->getParam("ClientTransactionID")->value().toInt() : 0;

    JsonDocument doc;
    doc["ClientTransactionID"] = client_id;
    doc["ServerTransactionID"] = millis() / 1000;
    doc["ErrorNumber"] = 0;
    doc["ErrorMessage"] = "";
    doc["Value"] = shutter_state;

    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
  });

  // --- PUT: Abort Shutter ---
  server->on("/api/v1/dome/0/abortshutter", HTTP_PUT, [roof_open, roof_close](AsyncWebServerRequest *request) {
    uint32_t client_id = request->hasParam("ClientTransactionID", true) ? request->getParam("ClientTransactionID", true)->value().toInt() : 0;
    
    // Immediately de-energize both directional relays to halt movement
    roof_open->turn_off();
    roof_close->turn_off();

    JsonDocument doc;
    doc["ClientTransactionID"] = client_id;
    doc["ServerTransactionID"] = millis() / 1000;
    doc["ErrorNumber"] = 0; // 0 indicates success
    doc["ErrorMessage"] = "";

    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
  });

  // --- PUT: Open Shutter ---
  // Note: Alpaca sends PUT requests with application/x-www-form-urlencoded payloads
  server->on("/api/v1/dome/0/openshutter", HTTP_PUT, [roof_open](AsyncWebServerRequest *request) {
    uint32_t client_id = request->hasParam("ClientTransactionID", true) ? request->getParam("ClientTransactionID", true)->value().toInt() : 0;
    
    // Command the ESPHome switch
    roof_open->turn_on();

    JsonDocument doc;
    doc["ClientTransactionID"] = client_id;
    doc["ServerTransactionID"] = millis() / 1000;
    doc["ErrorNumber"] = 0;
    doc["ErrorMessage"] = "";

    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
  });
  
  // --- PUT: Close Shutter ---
  server->on("/api/v1/dome/0/closeshutter", HTTP_PUT, [roof_close](AsyncWebServerRequest *request) {
    uint32_t client_id = request->hasParam("ClientTransactionID", true) ? request->getParam("ClientTransactionID", true)->value().toInt() : 0;
    
    roof_close->turn_on();

    JsonDocument doc;
    doc["ClientTransactionID"] = client_id;
    doc["ServerTransactionID"] = millis() / 1000;
    doc["ErrorNumber"] = 0;
    doc["ErrorMessage"] = "";

    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
  });
}
