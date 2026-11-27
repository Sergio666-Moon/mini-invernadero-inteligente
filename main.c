// Librerías principales
#include <stdio.h>                  // printf: mostrar mensajes en consola
#include <string.h>                 // memcmp: comparar UID de tarjetas

// Librerías de FreeRTOS
#include "freertos/FreeRTOS.h"      // Funciones del sistema FreeRTOS
#include "freertos/task.h"          // Crear y controlar tareas

// Librerías de comunicación y control
#include "driver/i2c_master.h"      // Comunicación I2C con el PN532
#include "driver/ledc.h"            // Generación de PWM para el servomotor
#include "dht.h"                    // Lectura del sensor DHT11
#include "red.h"                    // Conexión y publicación de datos por red


// Definición de pines GPIO
#define SDA_GPIO 6                  // Pin SDA: datos I2C
#define SCL_GPIO 7                  // Pin SCL: reloj I2C
#define DHT_GPIO 0                  // Pin del sensor DHT11
#define SERVO_GPIO 11               // Pin de señal del servomotor
#define PN532_ADDR 0x24             // Dirección I2C del lector RFID

// Temperaturas de control
#define TEMP_ABRIR 30.0f            // Temperatura para abrir ventana
#define TEMP_CERRAR 27.0f           // Temperatura para cerrar ventana

// Ángulos del servomotor
#define ANG_CERRADO 0             // Posición de ventana cerrada
#define ANG_ABIERTO 100              // Posición de ventana abierta


// UID de la tarjeta autorizada
static const uint8_t UID_AUTORIZADO[4] = {
    0x60, 0x38, 0xCA, 0x5C
};                                  // Identificador de tarjeta permitida


// Variables globales
static i2c_master_dev_handle_t dev; // Identificador del dispositivo I2C
static volatile bool ventana_abierta = false; // Estado de la ventana
static float ult_t = 0, ult_h = 0;  // Última temperatura y humedad


// CONTROL DEL SERVOMOTOR
static void servo_angulo(int grados)
{
    uint32_t us = 500 + (grados * 2000) / 180;
    // Convierte grados a microsegundos de señal PWM

    uint32_t duty = (us * (1 << 14)) / 20000;
    // Calcula ciclo de trabajo PWM de 14 bits

    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    // Establece el ciclo de trabajo del PWM

    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    // Actualiza la señal PWM del servomotor
}


// CONTROL DE LA VENTANA
static void ventana(bool abrir)
{
    ventana_abierta = abrir;
    // Actualiza el estado de la ventana

    servo_angulo(abrir ? ANG_ABIERTO : ANG_CERRADO);
    // Mueve el servo: abre o cierra

    printf("Ventana %s\n", abrir ? "ABIERTA" : "CERRADA");
    // Muestra el estado en consola

    red_publicar(ult_t, ult_h, abrir);
    // Envía temperatura, humedad y estado por red
}


// INICIALIZACIÓN DEL SERVOMOTOR
static void servo_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE, // Modo de baja velocidad
        .duty_resolution = LEDC_TIMER_14_BIT, // Resolución de 14 bits
        .timer_num = LEDC_TIMER_0,        // Temporizador número 0
        .freq_hz = 50,                    // Frecuencia de 50 Hz
        .clk_cfg = LEDC_AUTO_CLK,         // Reloj automático
    };

    ledc_timer_config(&timer);
    // Configura el temporizador PWM

    ledc_channel_config_t ch = {
        .gpio_num = SERVO_GPIO,           // Pin del servomotor
        .speed_mode = LEDC_LOW_SPEED_MODE,// Modo de baja velocidad
        .channel = LEDC_CHANNEL_0,        // Canal PWM 0
        .timer_sel = LEDC_TIMER_0,        // Temporizador seleccionado
        .duty = 0,                        // Ciclo inicial en cero
        .hpoint = 0,                      // Punto de inicio
    };

    ledc_channel_config(&ch);
    // Configura el canal PWM
}


// COMUNICACIÓN CON EL LECTOR RFID PN532
static esp_err_t pn_cmd(
    const uint8_t *frame,
    size_t len,
    uint8_t *resp,
    size_t rlen,
    int timeout_ms)
{
    esp_err_t e = i2c_master_transmit(dev, frame, len, 100);
    // Envía comando al PN532 mediante I2C

    if (e != ESP_OK) return e;
    // Si ocurre un error, termina la función

    uint8_t ack[8];                   // Buffer de confirmación
    int t = 0;                        // Contador de tiempo

    while (1) {
        e = i2c_master_receive(dev, ack, 7, 100);
        // Recibe confirmación ACK del lector

        if (e == ESP_OK && (ack[0] & 1)) break;
        // Si recibe confirmación, sale del ciclo

        vTaskDelay(pdMS_TO_TICKS(10));
        // Espera 10 milisegundos

        if ((t += 10) > 200) return ESP_ERR_TIMEOUT;
        // Si supera 200 ms, genera tiempo agotado
    }

    t = 0;                            // Reinicia contador

    while (1) {
        e = i2c_master_receive(dev, resp, rlen, 100);
        // Recibe respuesta del lector RFID

        if (e == ESP_OK && (resp[0] & 1)) return ESP_OK;
        // Si la respuesta es válida, termina correctamente

        vTaskDelay(pdMS_TO_TICKS(20));
        // Espera 20 milisegundos

        if ((t += 20) > timeout_ms) return ESP_ERR_TIMEOUT;
        // Si supera el tiempo permitido, genera error
    }
}


// TAREA DEL SENSOR DHT11
static void tarea_dht(void *arg)
{
    float temp, hum;                  // Variables de temperatura y humedad

    while (1) {                       // Ciclo infinito

        if (dht_read_float_data(
            DHT_TYPE_DHT11, DHT_GPIO, &hum, &temp) == ESP_OK) {
            // Lee los datos del sensor DHT11

            printf("Temp: %.1f C  Hum: %.1f %%\n", temp, hum);
            // Muestra temperatura y humedad

            ult_t = temp;
            ult_h = hum;
            // Guarda las últimas mediciones

            red_publicar(temp, hum, ventana_abierta);
            // Publica los datos mediante la red

            if (temp > TEMP_ABRIR && !ventana_abierta)
                ventana(true);
            // Si supera 30 °C y está cerrada, abre

            else if (temp <= TEMP_CERRAR && ventana_abierta)
                ventana(false);
            // Si baja a 27 °C o menos y está abierta, cierra

        } else {
            printf("Error leyendo DHT11\n");
            // Muestra error de lectura
        }

        vTaskDelay(pdMS_TO_TICKS(2000));
        // Espera 2 segundos antes de otra lectura
    }
}


// TAREA DEL LECTOR RFID
static void tarea_rfid(void *arg)
{
    uint8_t resp[32];                 // Buffer para recibir respuestas

    // Comando para inicializar el lector PN532
    const uint8_t sam[] = {
        0x00,0x00,0xFF,0x05,0xFB,0xD4,
        0x14,0x01,0x00,0x01,0x16,0x00
    };

    // Comando para detectar tarjetas RFID
    const uint8_t read_tag[] = {
        0x00,0x00,0xFF,0x04,0xFC,0xD4,
        0x4A,0x01,0x00,0xE1,0x00
    };

    // Comando para cancelar la búsqueda
    const uint8_t cancel[] = {
        0x00,0x00,0xFF,0x00,0xFF,0x00
    };

    pn_cmd(sam, sizeof(sam), resp, 10, 500);
    // Inicializa el modo de funcionamiento del PN532

    printf("Lector listo. Acerca una tarjeta...\n");
    // Mensaje de espera de tarjeta

    while (1) {                       // Ciclo infinito

        esp_err_t e = pn_cmd(
            read_tag, sizeof(read_tag), resp, 24, 1000);
        // Envía comando para buscar tarjetas

        if (e == ESP_OK && resp[8] >= 1) {
            // Verifica si recibió una tarjeta

            int n = resp[13];         // Obtiene longitud del UID

            printf("UID: ");
            // Muestra identificador

            for (int i = 0; i < n; i++)
                printf("%02X ", resp[14 + i]);
            // Recorre e imprime los bytes del UID

            printf("\n");

            if (n == 4 &&
                memcmp(&resp[14], UID_AUTORIZADO, 4) == 0) {
                // Compara UID leído con UID autorizado

                printf("Acceso AUTORIZADO\n");
                // Informa que la tarjeta es válida

                ventana(!ventana_abierta);
                // Cambia el estado de la ventana
            } else {
                printf("Acceso denegado\n");
                // Rechaza tarjetas no autorizadas
            }

            vTaskDelay(pdMS_TO_TICKS(1500));
            // Espera 1.5 segundos para evitar lecturas repetidas

        } else {
            i2c_master_transmit(
                dev, cancel, sizeof(cancel), 100);
            // Cancela la búsqueda actual

            vTaskDelay(pdMS_TO_TICKS(100));
            // Espera 100 milisegundos
        }
    }
}


// FUNCIÓN PRINCIPAL
void app_main(void)
{
    red_init();
    // Inicializa la conexión de red

    servo_init();
    // Inicializa el servomotor

    ventana(false);
    // Inicia con la ventana cerrada


    // CONFIGURACIÓN DEL BUS I2C
    i2c_master_bus_handle_t bus;
    // Identificador del bus I2C

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,         // Puerto I2C número 0
        .sda_io_num = SDA_GPIO,        // Pin de datos SDA
        .scl_io_num = SCL_GPIO,        // Pin de reloj SCL
        .clk_source = I2C_CLK_SRC_DEFAULT, // Reloj predeterminado
        .glitch_ignore_cnt = 7,        // Filtro contra interferencias
        .flags.enable_internal_pullup = true, // Pull-up interno
    };

    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bus));
    // Crea e inicializa el bus I2C

    vTaskDelay(pdMS_TO_TICKS(500));
    // Espera medio segundo


    // CONFIGURACIÓN DEL DISPOSITIVO PN532
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, // Dirección de 7 bits
        .device_address = PN532_ADDR,          // Dirección del PN532
        .scl_speed_hz = 100000,                // Velocidad de 100 kHz
    };

    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dev_cfg, &dev));
    // Agrega el PN532 al bus I2C


    // CREACIÓN DE TAREAS
    xTaskCreate(tarea_dht, "dht", 6144, NULL, 5, NULL);
    // Crea tarea del sensor DHT11

    xTaskCreate(tarea_rfid, "rfid", 4096, NULL, 5, NULL);
    // Crea tarea del lector RFID
}
