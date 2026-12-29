#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BAMBU_MAX_PRINTERS    4
#define BAMBU_MAX_DISCOVERED  8
#define BAMBU_MAX_AMS_UNITS   4
#define BAMBU_TRAYS_PER_AMS   4

typedef struct {
    bool configured;
    char name[32];
    char ip[24];
    char serial[24];
    char access_code[16];
} bambu_printer_cfg_t;

typedef struct {
    char name[32];
    char model[24];
    char ip[24];
    char serial[24];
} bambu_discovered_t;

typedef struct {
    bool     present;
    char     material[16];
    uint32_t color_rgb;     /* 0xRRGGBB */
    int      remain_pct;    /* 0..100, or -1 if unknown */
    int      temp_min;
    int      temp_max;
} bambu_ams_tray_t;

typedef struct {
    bool             present;
    int              humidity;  /* 1..5 scale from Bambu */
    float            temp_c;
    bambu_ams_tray_t trays[BAMBU_TRAYS_PER_AMS];
} bambu_ams_unit_t;

typedef enum {
    BAMBU_CONN_DISCONNECTED = 0,
    BAMBU_CONN_CONNECTING,
    BAMBU_CONN_CONNECTED,
    BAMBU_CONN_ERROR,
} bambu_conn_state_t;

typedef struct {
    bambu_conn_state_t conn_state;
    bool               has_data;
    int64_t            last_msg_ms;

    /* Print job state */
    char  gcode_state[20];   /* IDLE, RUNNING, PAUSE, FINISH, FAILED, PREPARE */
    char  subtask_name[64];
    char  gcode_file[96];
    int   plate_idx;
    int   progress_pct;      /* 0..100 */
    int   remaining_min;
    int   layer_num;
    int   total_layers;
    int64_t start_epoch;     /* Unix timestamp when active print started (0 if unknown) */
    int64_t end_epoch;       /* Unix timestamp when active print will end (0 if unknown) */
    int64_t printer_epoch;   /* Latest Unix timestamp reported by printer (0 if unavailable) */
    int   speed_level;       /* 1=Silent, 2=Standard, 3=Sport, 4=Ludicrous */
    int   wifi_rssi;

    /* Temperatures (C) */
    float nozzle_temp;
    float nozzle_target;
    float bed_temp;
    float bed_target;
    float chamber_temp;

    /* Fans (0..100%) */
    int   part_fan_pct;
    int   aux_fan_pct;
    int   chamber_fan_pct;

    /* Lights */
    bool  chamber_light_on;

    /* Printer notifications (HMS / print_error / active stage) */
    int      notif_level;        /* 0=none, 1=info/stage, 2=warning/error */
    int      hms_count;
    uint32_t print_error_code;
    char     notification[96];
    char     notif_code[36];
    char     notif_detail[220];

    /* AMS & External spool */
    int              active_tray; /* 0..15 for AMS, 254=external, 255=none */
    int              ams_count;
    bambu_ams_unit_t ams[BAMBU_MAX_AMS_UNITS];
    bambu_ams_tray_t vt_tray;
} bambu_telemetry_t;
