/* GERADO por wifi/gen_reg.py -- nao editar.
 *
 * Tabelas regulatorias do IDF (components/esp_wifi/regulatory/
 * esp_wifi_regulatory.c, metade sem CONFIG_SOC_WIFI_SUPPORT_5G = a do
 * ESP32-S3).  Layout replicado: wifi_regdomain_t 3 B, wifi_reg_rule_t
 * 4 B (bitfields ushort), wifi_regulatory_t 10 B.
 */

#include "u.h"

typedef struct WifiRegRule WifiRegRule;
struct WifiRegRule {
	uchar	start_channel;
	uchar	end_channel;
	ushort	max_bandwidth : 3;
	ushort	max_eirp : 6;
	ushort	is_dfs : 1;
	ushort	reserved : 6;
};

typedef struct WifiRegulatory WifiRegulatory;
struct WifiRegulatory {
	uchar		n_reg_rules;
	WifiRegRule	reg_rules[2];
};

typedef struct WifiRegdomain WifiRegdomain;
struct WifiRegdomain {
	char	cn[2];
	uchar	regulatory_type;
};

char *wifi_reg_index[21] = {
	[ 0] = "DEFAULT",
	[ 1] = "CE",
	[ 2] = "ACMA",
	[ 3] = "ANATEL",
	[ 4] = "ISED",
	[ 5] = "SRRC",
	[ 6] = "OFCA",
	[ 7] = "WPC",
	[ 8] = "MIC",
	[ 9] = "KCC",
	[10] = "IFETEL",
	[11] = "RCM",
	[12] = "NCC",
	[13] = "FCC",
	[14] = "GT",
	[15] = "KE",
	[16] = "KP",
	[17] = "MY",
	[18] = "PK",
	[19] = "TG",
	[20] = "MAX",
};

const WifiRegdomain regdomain_table[] = {
    {"01", 0},
    {"EU", 10},
    {"AD", 10},
    {"AE", 10},
    {"AF", 10},
    {"AI", 10},
    {"AL", 10},
    {"AM", 10},
    {"AN", 10},
    {"AR", 10},
    {"AS", 13},
    {"AT", 10},
    {"AU", 11},
    {"AW", 10},
    {"AZ", 10},
    {"BA", 10},
    {"BB", 10},
    {"BD", 10},
    {"BE", 10},
    {"BF", 10},
    {"BG", 10},
    {"BH", 10},
    {"BL", 10},
    {"BM", 13},
    {"BN", 10},
    {"BO", 10},
    {"BR", 12},
    {"BS", 10},
    {"BT", 10},
    {"BW", 10},
    {"BY", 10},
    {"BZ", 12},
    {"CA", 11},
    {"CF", 10},
    {"CH", 10},
    {"CI", 10},
    {"CL", 10},
    {"CN", 10},
    {"CO", 10},
    {"CR", 11},
    {"CU", 9},
    {"CX", 10},
    {"CY", 10},
    {"CZ", 10},
    {"DE", 10},
    {"DK", 10},
    {"DM", 13},
    {"DO", 13},
    {"DZ", 10},
    {"EC", 12},
    {"EE", 10},
    {"EG", 10},
    {"ES", 10},
    {"ET", 10},
    {"FI", 10},
    {"FM", 13},
    {"FO", 10},
    {"FR", 10},
    {"GB", 10},
    {"GD", 13},
    {"GE", 10},
    {"GF", 10},
    {"GH", 10},
    {"GI", 10},
    {"GL", 10},
    {"GP", 10},
    {"GR", 10},
    {"GT", 14},
    {"GU", 13},
    {"GY", 12},
    {"HK", 11},
    {"HN", 10},
    {"HR", 10},
    {"HT", 13},
    {"HU", 10},
    {"ID", 14},
    {"IE", 10},
    {"IL", 10},
    {"IM", 10},
    {"IN", 12},
    {"IR", 10},
    {"IS", 10},
    {"IT", 10},
    {"JM", 10},
    {"JO", 10},
    {"JP", 8},
    {"KE", 15},
    {"KH", 10},
    {"KN", 10},
    {"KP", 16},
    {"KR", 9},
    {"KW", 10},
    {"KY", 12},
    {"KZ", 10},
    {"LB", 10},
    {"LC", 10},
    {"LI", 10},
    {"LK", 10},
    {"LS", 10},
    {"LT", 10},
    {"LU", 10},
    {"LV", 10},
    {"MA", 10},
    {"MC", 10},
    {"MD", 10},
    {"ME", 10},
    {"MF", 10},
    {"MH", 13},
    {"MK", 10},
    {"MN", 10},
    {"MO", 9},
    {"MP", 13},
    {"MQ", 10},
    {"MR", 10},
    {"MT", 10},
    {"MU", 10},
    {"MV", 10},
    {"MW", 10},
    {"MX", 10},
    {"MY", 17},
    {"NA", 10},
    {"NG", 10},
    {"NI", 13},
    {"NL", 10},
    {"NO", 10},
    {"NP", 10},
    {"NZ", 11},
    {"OM", 10},
    {"PA", 11},
    {"PE", 10},
    {"PF", 10},
    {"PG", 10},
    {"PH", 10},
    {"PK", 18},
    {"PL", 10},
    {"PM", 10},
    {"PR", 13},
    {"PT", 10},
    {"PW", 13},
    {"PY", 10},
    {"QA", 10},
    {"RE", 10},
    {"RO", 10},
    {"RS", 10},
    {"RU", 10},
    {"RW", 10},
    {"SA", 10},
    {"SE", 10},
    {"SG", 9},
    {"SI", 10},
    {"SK", 10},
    {"SM", 10},
    {"SN", 10},
    {"SR", 10},
    {"SV", 10},
    {"SX", 10},
    {"SY", 10},
    {"TC", 10},
    {"TD", 10},
    {"TG", 19},
    {"TH", 10},
    {"TN", 10},
    {"TR", 10},
    {"TT", 10},
    {"TW", 12},
    {"TZ", 10},
    {"UA", 10},
    {"UG", 10},
    {"US", 13},
    {"UY", 10},
    {"UZ", 10},
    {"VA", 10},
    {"VC", 10},
    {"VE", 12},
    {"VI", 13},
    {"VN", 9},
    {"VU", 10},
    {"WF", 10},
    {"WS", 10},
    {"YE", 10},
    {"YT", 10},
    {"ZA", 10},
    {"ZW", 10},
    {"##", 20}, /* Sentinel: end of table; not a real country code — do not use as wifi_country_t.cc. */
};

const WifiRegulatory regulatory_data[] = {
    /* 0 */
    {
        1,  /* Number of rules */
        {
            { 1, 11, 2, 20, 0, 0 },  /* chan:1~11, max_bw:40M, max_power:20(dBm), dfs:0, reserved.*/
        }
    },
    /* 1 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 20, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:20(dBm), dfs:0, reserved.*/
        }
    },
    /* 2 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 36, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:36(dBm), dfs:0, reserved.*/
        }
    },
    /* 3 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 30, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:30(dBm), dfs:0, reserved.*/
        }
    },
    /* 4 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 36, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:36(dBm), dfs:0, reserved.*/
        }
    },
    /* 5 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 20, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:20(dBm), dfs:0, reserved.*/
        }
    },
    /* 6 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 36, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:36(dBm), dfs:0, reserved.*/
        }
    },
    /* 7 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 30, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:30(dBm), dfs:0, reserved.*/
        }
    },
    /* 8 */
    {
        2,  /* Number of rules */
        {
            { 1, 13, 2, 20, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:20(dBm), dfs:0, reserved.*/
            { 14, 14, 1, 20, 0, 0 },  /* chan:14~14, max_bw:20M, max_power:20(dBm), dfs:0, reserved.*/
        }
    },
    /* 9 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 23, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:23(dBm), dfs:0, reserved.*/
        }
    },
    /* 10 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 20, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:20(dBm), dfs:0, reserved.*/
        }
    },
    /* 11 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 36, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:36(dBm), dfs:0, reserved.*/
        }
    },
    /* 12 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 30, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:30(dBm), dfs:0, reserved.*/
        }
    },
    /* 13 */
    {
        1,  /* Number of rules */
        {
            { 1, 11, 2, 30, 0, 0 },  /* chan:1~11, max_bw:40M, max_power:30(dBm), dfs:0, reserved.*/
        }
    },
    /* 14 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 26, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:26(dBm), dfs:0, reserved.*/
        }
    },
    /* 15 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 33, 0, 0 },  /* chan:1~13, max_bw:40M, max_power:33(dBm), dfs:0, reserved.*/
        }
    },
    /* 16 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 1, 20, 0, 0 },  /* chan:1~13, max_bw:20M, max_power:20(dBm), dfs:0, reserved.*/
        }
    },
    /* 17 */
    {
        1,  /* Number of rules */
        {
            { 1, 14, 2, 26, 0, 0 },  /* chan:1~14, max_bw:40M, max_power:26(dBm), dfs:0, reserved.*/
        }
    },
    /* 18 */
    {
        1,  /* Number of rules */
        {
            { 1, 14, 2, 30, 0, 0 },  /* chan:1~14, max_bw:40M, max_power:30(dBm), dfs:0, reserved.*/
        }
    },
    /* 19 */
    {
        1,  /* Number of rules */
        {
            { 1, 13, 2, 20, 1, 0 },  /* chan:1~13, max_bw:40M, max_power:20(dBm), dfs:1, reserved.*/
        }
    },
};
