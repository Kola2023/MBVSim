// Сохранение и загрузка проекта, обмен данными через CSV,
// импорт файлов Modbus Poll / Modbus Slave.
#pragma once

#include "../core/project.h"

#include <string>

namespace mb {

// Версия схемы файла проекта.
//   1 — первая: каналы назывались links, протокол подразумевался Modbus.
//   2 — каналы называются channels, у канала и устройства есть явный protocol.
// Читаются обе; пишется всегда последняя. Файл с бо́льшим номером программа
// открывать отказывается: потерять при чтении половину настроек хуже, чем
// сказать, что программу надо обновить.
inline constexpr int kSchemaVersion = 7;   // 3 — точки МЭК, 4 — M-Bus, 5 — BACnet,
                                          // 6 — листы и свойства регистров,
                                          // 7 — точки и сборки EtherNet/IP

// --- Собственный формат (.mbv, внутри JSON в UTF-8) -------------------------
bool saveProjectFile(const Project& p, const std::string& path, std::string& err);
bool loadProjectFile(Project& p, const std::string& path, std::string& err);

// --- CSV -------------------------------------------------------------------
// Экспорт: «Таблица;Адрес;Значение;Hex». Импорт понимает тот же формат,
// а также упрощённый «Адрес;Значение».
bool exportDeviceCsv(const SlaveDevice& d, const std::string& path, std::string& err);
bool importDeviceCsv(SlaveDevice& d, const std::string& path, std::string& err,
                     int& imported);
bool exportTrafficText(const TrafficLog& log, const std::string& path, bool decode,
                       std::string& err);

// --- Импорт конфигураций Modbus Poll (.mbp) и Modbus Slave (.mbs) ----------
struct ImportReport {
    int  links = 0, devices = 0, polls = 0, blocks = 0;
    bool recognized = false;      // формат опознан
    std::string note;             // что удалось и что нет
};
bool importModbusToolFile(Project& p, const std::string& path, ImportReport& rep,
                          std::string& err);

}  // namespace mb
