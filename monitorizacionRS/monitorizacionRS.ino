#include <WiFi.h>
#include <Firebase_ESP_Client.h>
#include "DHT.h"
#include <Adafruit_BMP280.h>
#include <MHZ19.h>

// Proveedores de tokens y helpers para Firebase
#include "addons/TokenHelper.h"
#include "addons/RTDBHelper.h"

// ----------- CONFIGURACIÓN RED Y FIREBASE -----------
#define WIFI_SSID "nombredetuwifi"
#define WIFI_PASSWORD "contraseñadetuwifi" 
#define API_KEY "apikeydetuBBDD"
#define DATABASE_URL "urldetuBBDD"

// Objetos de Firebase
FirebaseData fbdo;
FirebaseAuth auth;
FirebaseConfig config;

// ----------- CONFIGURACIÓN SENSORES -----------
#define DHTPIN 4
#define DHTTYPE DHT11
DHT dht(DHTPIN, DHTTYPE);
Adafruit_BMP280 bmp;
#define RX_PIN 16
#define TX_PIN 17
#define BAUDRATE 9600
HardwareSerial miSerie(2);
MHZ19 mhz(&miSerie);

// ----------- RTOS: ESTRUCTURA Y MUTEX -----------
// Semáforo para proteger la lectura/escritura de datos
SemaphoreHandle_t mutexDatos;

// Estructura global para guardar los últimos datos leídos
struct DatosSensores {
  float dht_temp = 0;
  float dht_hum = 0;
  float bmp_temp = 0;
  float bmp_pres = 0;
  int mhz_co2 = 0;
} datos;


// ----------- TAREA DHT11 -----------
void tareadht11(void *pvParameter) {
  while (1) {
    float h = dht.readHumidity();
    float t = dht.readTemperature();

    if (!isnan(h) && !isnan(t)) {
      if (xSemaphoreTake(mutexDatos, portMAX_DELAY)) {
        datos.dht_temp = t;
        datos.dht_hum = h;
        xSemaphoreGive(mutexDatos); 
      }
      Serial.printf("DHT11 -> Temp: %.2f°C, Hum: %.2f%%\n", t, h);
    } else {
      Serial.println("Error al leer DHT11!");
    }
    vTaskDelay(5000 / portTICK_PERIOD_MS); //Lee cada 5s
  }
}


// ----------- TAREA MH-Z19 (CO2) -----------
void tareaCO2(void *pvParameter) {
  vTaskDelay(2000 / portTICK_PERIOD_MS);
  for (;;) {
    MHZ19_RESULT response = mhz.retrieveData();
    
    if (response == MHZ19_RESULT_OK) {
      if (xSemaphoreTake(mutexDatos, portMAX_DELAY)) {
        datos.mhz_co2 = mhz.getCO2();
        xSemaphoreGive(mutexDatos);
      }
      Serial.printf("MH-Z19 -> CO2: %d ppm\n", mhz.getCO2());
    } else {
      Serial.print("Error al leer MH-Z19, código: ");
      Serial.println(response);
    }
    vTaskDelay(10000 / portTICK_PERIOD_MS); // Lee cada 10s
  }
}

// ----------- TAREA BMP280 -----------
void tareaBMP280(void *pvParameter) {
  if (!bmp.begin()) {
    Serial.println("No se encontró BMP280");
    vTaskDelete(NULL); 
  }

  bmp.setSampling(Adafruit_BMP280::MODE_NORMAL, Adafruit_BMP280::SAMPLING_X2, Adafruit_BMP280::SAMPLING_X16, Adafruit_BMP280::FILTER_X16, Adafruit_BMP280::STANDBY_MS_500);

  for (;;) {
    if (xSemaphoreTake(mutexDatos, portMAX_DELAY)) {
      datos.bmp_temp = bmp.readTemperature();
      datos.bmp_pres = bmp.readPressure();
      xSemaphoreGive(mutexDatos);
    }
    Serial.printf("BMP280 -> Temp: %.2f°C, Presion: %.2f Pa\n", bmp.readTemperature(), bmp.readPressure());
    vTaskDelay(2000 / portTICK_PERIOD_MS); // Lee cada 2s
  }
}

// ----------- TAREA FIREBASE (MODO HISTORIAL) -----------
void tareaFirebase(void *pvParameter) {
  DatosSensores datosLocales;

  for (;;) {
    if (WiFi.status() == WL_CONNECTED && Firebase.ready()) {
      
      // 1. Copiamos los datos del Mutex
      if (xSemaphoreTake(mutexDatos, portMAX_DELAY)) {
        datosLocales = datos;
        xSemaphoreGive(mutexDatos);
      }

      // 2. Creamos el objeto JSON 
      FirebaseJson json;
      json.add("temp", datosLocales.dht_temp);
      json.add("hum", datosLocales.dht_hum);
      json.add("co2", datosLocales.mhz_co2);
      json.add("presion", datosLocales.bmp_pres); 
      
      //  Ponemos el timestamp para que dentro de cada ID veamos los datos Y la hora
      json.set("hora/.sv", "timestamp"); 

      // 3. Enviamos al historial 
      if (Firebase.RTDB.pushJSON(&fbdo, "/lecturas_historial", &json)) {
        Serial.println("--- Registro histórico guardado con éxito ---");
        Serial.printf("ID: %s\n", fbdo.pushName().c_str());
      } else {
        Serial.printf("Error historial: %s\n", fbdo.errorReason().c_str());
      }

      // 4. Actualizamos el Valor Actual
      Firebase.RTDB.setJSON(&fbdo, "/valor_actual", &json);
    }
    

    vTaskDelay(10000 / portTICK_PERIOD_MS);
  }
}
// ----------- SETUP -----------
void setup() {
  Serial.begin(115200); 
  dht.begin();

  // Inicializar comunicación con MH-Z19B por UART2
  miSerie.begin(BAUDRATE, SERIAL_8N1, RX_PIN, TX_PIN);  
  mhz.setAutoCalibration(false); 
  Serial.println(F("Autocalibración del MH-Z19 desactivada."));

  // Crear el Mutex
  mutexDatos = xSemaphoreCreateMutex();

  // Conectar a WiFi
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Conectando a WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    Serial.print(".");
    delay(300);
  }
  Serial.println("\nConectado a la red WiFi");

  // Configurar e iniciar Firebase
  //config.api_key = API_KEY;
  config.signer.test_mode = true; //Cambiar reglas de Firease, está en modo test!!
  config.database_url = DATABASE_URL;
  auth.user.email = "";               
  auth.user.password = "";
  Firebase.begin(&config, &auth);
  Firebase.reconnectWiFi(true); // Autoreconectar si se cae el WiFi

  // Creación de tareas RTOS 
  xTaskCreate(&tareadht11, "tareadht11", 4096, NULL, 1, NULL);
  xTaskCreate(&tareaBMP280, "tareaBMP280", 4096, NULL, 1, NULL);
  xTaskCreate(&tareaCO2, "tareaCO2", 5120, NULL, 2, NULL);
  xTaskCreate(&tareaFirebase, "tareaFirebase", 8192, NULL, 1, NULL); // Más stack para WiFi/Firebase
}

void loop() {
}