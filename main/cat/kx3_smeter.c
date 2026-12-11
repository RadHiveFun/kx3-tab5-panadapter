#include "kx3_smeter.h"
#include <string.h>

static bool fresh(uint32_t now, uint32_t then)
{
    return (uint32_t)(now - then) <= KX3_SMETER_MAX_AGE_MS;
}

void kx3_smeter_reset(kx3_smeter_t *m)
{
    memset(m, 0, sizeof(*m));
    m->k3_mode = m->raw = m->sample_mode = -1;
}

void kx3_smeter_rx_state(kx3_smeter_t *m, bool tx, uint32_t now)
{
    if (!m->have_rx_state || m->transmitting != tx || tx)
        m->raw = -1;  /* Never resurrect the previous RX reading after TX. */
    m->have_rx_state = true;
    m->transmitting = tx;
    m->rx_at_ms = now;
}

bool kx3_smeter_consume(kx3_smeter_t *m, const char *msg, size_t len,
                       uint32_t now)
{
    if (!msg || len < 2) return false;
    if (msg[0] == 'K' && msg[1] == '3') {
        if (len == 4 && msg[3] == ';' && (msg[2] == '0' || msg[2] == '1')) {
            int mode = msg[2] - '0';
            if (mode != m->k3_mode) m->raw = -1;
            m->k3_mode = mode;
            m->mode_at_ms = now;
        }
        return true;
    }
    if (msg[0] != 'S' || msg[1] != 'M') return false;
    if (len != 7 || msg[6] != ';') return true;
    int raw = 0;
    for (size_t i = 2; i < 6; ++i) {
        if (msg[i] < '0' || msg[i] > '9') return true;
        raw = raw * 10 + msg[i] - '0';
    }
    if (m->k3_mode < 0 || !fresh(now, m->mode_at_ms) ||
        raw > (m->k3_mode == 1 ? 21 : 15) || !m->have_rx_state ||
        m->transmitting || !fresh(now, m->rx_at_ms)) return true;
    m->raw = raw;
    m->sample_mode = m->k3_mode;
    m->sample_at_ms = now;
    return true;
}

void kx3_smeter_read(const kx3_smeter_t *m, uint32_t now,
                    bool link_active, kx3_smeter_reading_t *out)
{
    *out = (kx3_smeter_reading_t){
        .raw = m->raw, .k3_mode = m->sample_mode, .age_ms = UINT32_MAX,
    };
    if (m->raw >= 0) out->age_ms = now - m->sample_at_ms;
    if (!link_active || m->raw < 0 || !m->have_rx_state || m->transmitting ||
        !fresh(now, m->rx_at_ms) || !fresh(now, m->sample_at_ms) ||
        !fresh(now, m->mode_at_ms) || m->sample_mode != m->k3_mode) return;

    /* G5 anchors: basic 6=S9, 9=+20, 12=+40, 15=+60;
     * extended 9=S9, 13=+20, 17=+40, 21=+60. Interpolate the
     * basic scale below S9 (six codes across the nine S-units). */
    if (m->sample_mode == 1)
        out->db_above_s9 = (m->raw - 9) * (m->raw <= 9 ? 6.0f : 5.0f);
    else
        out->db_above_s9 = (m->raw - 6) * (m->raw <= 6 ? 9.0f : 20.0f / 3.0f);
    out->valid = true;
}

int kx3_smeter_bar_value(const kx3_smeter_reading_t *r)
{
    if (!r->valid) return 0;
    float value = 48.0f + r->db_above_s9; /* existing S1..S9+20 scale */
    if (value <= 0.0f) return 0;
    if (value >= 68.0f) return 68;
    return (int)(value + 0.5f);
}
