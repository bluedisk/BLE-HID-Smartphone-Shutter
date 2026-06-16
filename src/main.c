/*
 * 리모트 셔터 애플리케이션.
 *
 * 시리얼 콘솔에서 문자를 읽어 BLE HID 동작으로 변환한다:
 *   a-z / A-Z  -> 키보드 키 입력
 *   +          -> 볼륨 업
 *   -          -> 볼륨 다운
 * '/'로 시작하는 입력은 제어 명령으로 처리한다(print_help() 참고).
 *
 * 모든 BLE/HID 작업은 hid.c에 있으며, 이 파일은 콘솔 앱 로직만 담는다.
 */

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_system.h"

#include "hid.h"

/* 시리얼 입력을 처리하는 태스크 핸들 (중복 생성 방지용) */
static TaskHandle_t s_serial_task;

/* 시리얼 문자 하나를 HID 동작으로 매핑한다. 처리하지 못하면 false 반환. */
static bool send_serial_char(char ch)
{
    esp_err_t err;

    /* 소문자: HID 키보드 usage 코드는 'a'가 0x04부터 시작 */
    if (ch >= 'a' && ch <= 'z') {
        err = hid_send_key(0, (uint8_t)(0x04 + ch - 'a'));
        printf("hid key '%c': %s\n", ch, esp_err_to_name(err));
        return true;
    }
    /* 대문자: Shift 모디파이어와 함께 전송 */
    if (ch >= 'A' && ch <= 'Z') {
        err = hid_send_key(HID_MOD_LEFT_SHIFT, (uint8_t)(0x04 + ch - 'A'));
        printf("hid key '%c': %s\n", ch, esp_err_to_name(err));
        return true;
    }
    /* '+' : 볼륨 업 (컨슈머 컨트롤) */
    if (ch == '+') {
        err = hid_send_consumer(HID_CONSUMER_VOLUME_UP);
        printf("hid media volume_up: %s\n", esp_err_to_name(err));
        return true;
    }
    /* '-' : 볼륨 다운 (컨슈머 컨트롤) */
    if (ch == '-') {
        err = hid_send_consumer(HID_CONSUMER_VOLUME_DOWN);
        printf("hid media volume_down: %s\n", esp_err_to_name(err));
        return true;
    }
    return false;  /* 매핑되지 않은 문자 */
}

/* 사용 가능한 시리얼 명령 목록을 출력한다. */
static void print_help(void)
{
    printf("\n" HID_DEVICE_NAME " serial commands\n");
    printf("  a-z / A-Z : send keyboard key\n");
    printf("  +         : volume up\n");
    printf("  -         : volume down\n");
    printf("  /help     : show this help\n");
    printf("  /status   : show BLE HID state\n");
    printf("  /battery N: set battery level 0-100\n");
    printf("  /unpair   : clear BLE bonds and reboot\n");
    printf("  /reboot   : reboot device\n\n");
}

/* 저장된 BLE 본딩을 삭제하고 재부팅한다(재페어링용). */
static void clear_bonds_and_reboot(void)
{
    int rc = hid_clear_bonds();
    printf("clear bonds: %s (%d)\n", rc == 0 ? "ok" : "failed", rc);
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));  /* 로그가 출력될 시간을 확보한 뒤 재부팅 */
    esp_restart();
}

/* '/'로 시작하는 제어 명령을 해석해 실행한다. */
static void handle_command(char *line)
{
    /* 앞쪽 '/' 문자를 모두 건너뛴다 */
    while (*line == '/') {
        line++;
    }

    printf("command /%s\n", line);

    if (strcmp(line, "help") == 0 || strcmp(line, "?") == 0) {
        print_help();
    } else if (strcmp(line, "status") == 0) {
        printf("name=%s connected=%s\n", HID_DEVICE_NAME, hid_is_connected() ? "yes" : "no");
    } else if (strncmp(line, "battery ", 8) == 0) {
        int level = atoi(line + 8);
        if (level < 0 || level > 100) {
            printf("battery: use /battery 0..100\n");
            return;
        }
        esp_err_t err = hid_set_battery_level((uint8_t)level);
        printf("battery=%d result=%s\n", level, esp_err_to_name(err));
    } else if (strcmp(line, "unpair") == 0) {
        clear_bonds_and_reboot();
    } else if (strcmp(line, "reboot") == 0) {
        esp_restart();
    } else {
        printf("unknown command: /%s\n", line);
        print_help();
    }
}

/* 시리얼 입력을 한 글자씩 읽어 처리하는 메인 루프 태스크. */
static void serial_task(void *arg)
{
    char line[96];        /* 명령 한 줄을 모으는 버퍼 */
    size_t line_len = 0;  /* 현재까지 모은 명령 길이 */

    print_help();
    while (true) {
        int c = fgetc(stdin);
        if (c == EOF || c == 0xFF) {
            /* 입력이 없으면 잠시 대기 후 재시도 */
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        /* 명령 모드: 줄을 모으는 중이거나 '/'로 시작하는 경우 */
        if (line_len > 0 || c == '/') {
            if (c == '\r') {
                continue;  /* CR은 무시 */
            }
            if (c == '\n') {
                /* 줄 끝: 명령 한 줄을 완성해 실행 */
                line[line_len] = '\0';
                if (line_len > 0 && line[0] == '/') {
                    handle_command(line);
                }
                line_len = 0;
                continue;
            }
            if (line_len < sizeof(line) - 1) {
                line[line_len++] = (char)c;
            } else {
                /* 버퍼를 넘으면 해당 줄을 폐기 */
                line_len = 0;
                printf("command too long\n");
            }
            continue;
        }

        /* 즉시 모드: 한 글자를 바로 HID 동작으로 전송 */
        if (c == '\r' || c == '\n') {
            continue;  /* 빈 줄 무시 */
        }
        if (!send_serial_char((char)c)) {
            printf("ignored '%c'; use a-z, +, -, or /help\n", isprint(c) ? c : '?');
        }
    }
}

/* 시리얼 태스크를 한 번만 생성한다. */
static void serial_task_start(void)
{
    if (s_serial_task == NULL) {
        xTaskCreate(serial_task, "serial_task", 4096, NULL, 5, &s_serial_task);
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(hid_init());  /* BLE/HID 초기화 후 광고 시작 */
    serial_task_start();          /* 시리얼 콘솔 시작 */
}
