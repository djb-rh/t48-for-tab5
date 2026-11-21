// The FreeRTOS the burner uses (a mutex, a few tasks, delays), on the launcher's THRD interface. Ticks are
// milliseconds here.
#pragma once
#include <stdint.h>
#include "papp/papp.h"
typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY PAPP_WAIT_FOREVER
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portTICK_PERIOD_MS 1
#ifdef __cplusplus
extern "C" {
#endif
void vTaskDelay(TickType_t ticks);
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                           unsigned prio, TaskHandle_t *out, int core, uint32_t caps);
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, unsigned prio,
                                   TaskHandle_t *out, int core);
void vTaskDeleteWithCaps(TaskHandle_t t);   /* NULL only: the calling task ends */
void vTaskDelete(TaskHandle_t t);
#ifdef __cplusplus
}
#endif
