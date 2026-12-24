#pragma once
namespace board { extern bool proven; }
inline int esp_ota_mark_app_valid_cancel_rollback() { board::proven = true; return 0; }
