#include <stdio.h> // Libreria de entrada y salida
#include "freertos/FreeRTOS.h" // Funciones de FreeRTOS
#include "freertos/task.h" // Manejo de tareas
#include "nvs_flash.h" // Memoria no volatil
#include "esp_wifi.h" // Configuracion Wi-Fi
#include "esp_event.h" // Manejo de eventos
#include "esp_netif.h" // Interfaz de red
#include "esp_http_client.h" // Cliente HTTP
#include "mqtt_client.h" // Cliente MQTT
#include "red.h" // Archivo de encabezado de red

#define WIFI_SSID   "WIFIMEX-2W83" // Nombre de la red Wi-Fi
#define WIFI_PASS   "WFj7Rg78a" // Contraseña Wi-Fi
#define MQTT_URI    "mqtt://192.168.18.65:1883" // Direccion del servidor MQTT
#define MQTT_USER   "Maximiliano" // Usuario MQTT
#define MQTT_PASS   "4451117817Max" // Contraseña MQTT
#define TS_API_KEY  "B2Q818R8Q097FCCT" // Clave API de ThingSpeak

#define DISP "\"dev\":{\"ids\":[\"mini_invernadero\"],\"name\":\"Mini invernadero\"}" // Identificacion del dispositivo

static esp_mqtt_client_handle_t cliente; // Manejador del cliente MQTT
static volatile bool mqtt_ok = false; // Estado de conexion MQTT
static bool mqtt_iniciado = false; // Control de inicio MQTT
static volatile bool wifi_ok = false; // Estado de conexion Wi-Fi
static volatile bool datos_ok = false; // Disponibilidad de datos
static float g_t = 0, g_h = 0; // Variables de temperatura y humedad
static bool g_v = false; // Estado actual de la ventana
static volatile bool g_vmax = false; // Indica si la ventana estuvo abierta desde el ultimo envio

static void discovery(void) // Funcion de descubrimiento de dispositivos
{
    const char *t = "{\"name\":\"Temperatura\",\"uniq_id\":\"inv_temp\","
        "\"stat_t\":\"invernadero/estado\",\"val_tpl\":\"{{ value_json.temp }}\","
        "\"unit_of_meas\":\"°C\",\"dev_cla\":\"temperature\"," DISP "}"; // Configuracion del sensor de temperatura

    const char *h = "{\"name\":\"Humedad\",\"uniq_id\":\"inv_hum\","
        "\"stat_t\":\"invernadero/estado\",\"val_tpl\":\"{{ value_json.hum }}\","
        "\"unit_of_meas\":\"%\",\"dev_cla\":\"humidity\"," DISP "}"; // Configuracion del sensor de humedad

    const char *v = "{\"name\":\"Ventana\",\"uniq_id\":\"inv_ventana\","
        "\"stat_t\":\"invernadero/estado\",\"val_tpl\":\"{{ value_json.ventana }}\"," DISP "}"; // Configuracion del sensor de ventana

    esp_mqtt_client_publish(cliente, "homeassistant/sensor/inv_temp/config", t, 0, 1, 1); // Publicar configuracion de temperatura
    esp_mqtt_client_publish(cliente, "homeassistant/sensor/inv_hum/config", h, 0, 1, 1); // Publicar configuracion de humedad
    esp_mqtt_client_publish(cliente, "homeassistant/sensor/inv_ventana/config", v, 0, 1, 1); // Publicar configuracion de ventana
}

static void mqtt_evento(void *arg, esp_event_base_t base, int32_t id, void *data) // Funcion de eventos MQTT
{
    if (id == MQTT_EVENT_CONNECTED) { // Verificar conexion MQTT
        mqtt_ok = true; // Activar estado de conexion
        printf("MQTT conectado\n"); // Mostrar mensaje
        discovery(); // Registrar sensores en Home Assistant
    } else if (id == MQTT_EVENT_DISCONNECTED) { // Verificar desconexion MQTT
        mqtt_ok = false; // Desactivar estado de conexion
        printf("MQTT desconectado\n"); // Mostrar mensaje
    } else if (id == MQTT_EVENT_ERROR) { // Verificar error MQTT
        printf("MQTT error de conexion\n"); // Mostrar mensaje de error
    }
}

static void mqtt_iniciar(void) // Funcion para iniciar MQTT
{
    printf("Iniciando MQTT hacia %s\n", MQTT_URI); // Mostrar direccion del servidor

    esp_mqtt_client_config_t cfg = { // Estructura de configuracion MQTT
        .broker.address.uri = MQTT_URI, // Direccion del servidor
        .credentials.username = MQTT_USER, // Usuario de acceso
        .credentials.authentication.password = MQTT_PASS, // Contraseña de acceso
    };

    cliente = esp_mqtt_client_init(&cfg); // Crear cliente MQTT
    esp_mqtt_client_register_event(cliente, ESP_EVENT_ANY_ID, mqtt_evento, NULL); // Registrar eventos MQTT
    esp_mqtt_client_start(cliente); // Iniciar cliente MQTT
    mqtt_iniciado = true; // Indicar que MQTT fue iniciado
}

static void wifi_evento(void *arg, esp_event_base_t base, int32_t id, void *data) // Funcion de eventos Wi-Fi
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) { // Detectar inicio de Wi-Fi
        esp_wifi_connect(); // Conectar a la red Wi-Fi
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) { // Detectar desconexion Wi-Fi
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data; // Obtener informacion de desconexion
        wifi_ok = false; // Desactivar estado de conexion
        printf("Wi-Fi desconectado (motivo %d), reintentando...\n", d->reason); // Mostrar motivo de desconexion
        esp_wifi_connect(); // Intentar reconectar
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) { // Detectar asignacion de direccion IP
        wifi_ok = true; // Activar estado de conexion
        printf("Wi-Fi conectado\n"); // Mostrar mensaje
        if (!mqtt_iniciado) mqtt_iniciar(); // Iniciar MQTT si no esta iniciado
    }
}

static void tarea_thingspeak(void *arg) // Tarea de envio a ThingSpeak
{
    while (1) { // Ciclo infinito
        vTaskDelay(pdMS_TO_TICKS(20000)); // Esperar 20 segundos
        if (!wifi_ok || !datos_ok) continue; // Verificar conexion y disponibilidad de datos

        int v = (g_v || g_vmax) ? 1 : 0; // Determinar estado de ventana
        g_vmax = false; // Reiniciar indicador de ventana abierta

        char url[200]; // Reservar espacio para la URL
        snprintf(url, sizeof(url),
            "http://api.thingspeak.com/update?api_key=%s&field1=%.1f&field2=%.1f&field3=%d", // Construir direccion de envio
            TS_API_KEY, g_t, g_h, v); // Insertar clave y valores de sensores

        esp_http_client_config_t cfg = { .url = url, .timeout_ms = 8000 }; // Configurar cliente HTTP y tiempo limite
        esp_http_client_handle_t c = esp_http_client_init(&cfg); // Crear cliente HTTP
        esp_err_t e = esp_http_client_perform(c); // Ejecutar solicitud HTTP

        if (e == ESP_OK) // Verificar envio correcto
            printf("ThingSpeak: HTTP %d\n", esp_http_client_get_status_code(c)); // Mostrar codigo de respuesta
        else // Si ocurre un error
            printf("ThingSpeak: sin conexion a internet\n"); // Mostrar error de conexion

        esp_http_client_cleanup(c); // Liberar recursos del cliente HTTP
    }
}

void red_init(void) // Funcion de inicializacion de red
{
    esp_err_t r = nvs_flash_init(); // Inicializar memoria NVS

    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) { // Verificar errores de memoria
        nvs_flash_erase(); // Borrar memoria NVS
        nvs_flash_init(); // Inicializar nuevamente NVS
    }

    esp_netif_init(); // Inicializar interfaz de red
    esp_event_loop_create_default(); // Crear ciclo de eventos
    esp_netif_create_default_wifi_sta(); // Crear interfaz Wi-Fi en modo estacion

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT(); // Obtener configuracion Wi-Fi predeterminada
    esp_wifi_init(&wcfg); // Inicializar controlador Wi-Fi
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_evento, NULL); // Registrar eventos Wi-Fi
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_evento, NULL); // Registrar evento de direccion IP

    wifi_config_t w = {0}; // Crear configuracion Wi-Fi vacia
    snprintf((char *)w.sta.ssid, sizeof(w.sta.ssid), "%s", WIFI_SSID); // Asignar nombre de red
    snprintf((char *)w.sta.password, sizeof(w.sta.password), "%s", WIFI_PASS); // Asignar contraseña de red
    esp_wifi_set_mode(WIFI_MODE_STA); // Establecer modo estacion
    esp_wifi_set_config(WIFI_IF_STA, &w); // Aplicar configuracion Wi-Fi
    esp_wifi_start(); // Iniciar Wi-Fi

    xTaskCreate(tarea_thingspeak, "ts", 6144, NULL, 4, NULL); // Crear tarea de envio a ThingSpeak
}

void red_publicar(float temp, float hum, bool ventana_abierta) // Funcion para publicar datos de sensores
{
    g_t = temp; g_h = hum; g_v = ventana_abierta; datos_ok = true; // Guardar temperatura, humedad y ventana

    if (ventana_abierta) g_vmax = true; // Registrar si la ventana estuvo abierta

    if (!mqtt_ok) return; // Salir si MQTT no esta conectado

    char js[96]; // Reservar espacio para mensaje JSON
    snprintf(js, sizeof(js), "{\"temp\":%.1f,\"hum\":%.1f,\"ventana\":\"%s\"}", // Construir mensaje JSON
             temp, hum, ventana_abierta ? "ABIERTA" : "CERRADA"); // Insertar valores de sensores y estado

    esp_mqtt_client_publish(cliente, "invernadero/estado", js, 0, 0, 0); // Publicar datos en el tema MQTT
}
