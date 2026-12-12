// Команды и уставки МЭК 60870-5 со стороны пункта управления — общие для 104 и
// 101: доставка у них разная, а разговор один и тот же.
//
//   пункт управления              станция
//   C_xx, активация         →
//                           ←     C_xx, подтверждение активации (ACT_CON)
//                           ←     C_xx, завершение активации (ACT_TERM) — у команд
//
// С выбором перед исполнением (Select/Execute) сначала уходит та же команда с
// битом S/E = 1 — «выбор»; станция подтверждает, и только тогда уходит
// исполнение. Отрицательное подтверждение (бит P/N) — отказ станции.
//
// Команда здесь ведётся одна за раз: пока не пришло подтверждение или не
// кончилось время, следующая ждёт. Так делает любой пункт управления — две
// незавершённые команды на один объект стандарт не разбирает.
#pragma once

#include "asdu.h"
#include "../../core/protocol.h"

#include <cstdint>
#include <string>

namespace mb {
namespace iec {

// Какой командой естественно управлять точкой такого типа: бит — однопозиционной,
// двухэлементная — двухпозиционной, измерение — уставкой того же вида.
// 0 — точкой этого типа не управляют.
uint8_t commandTypeFor(uint8_t pointType);

// Проверить значение для команды и разложить его по полям ASDU. Текст —
// то, что ввёл человек: «1», «вкл», «42.5». err — почему нельзя.
bool commandValueParse(uint8_t cmdType, const std::string& text, int32_t& iv, float& fv,
                       std::string& err);
// Подсказка к полю значения для этого типа команды.
const char* commandValueHint(uint8_t cmdType);

class CommandRunner {
public:
    explicit CommandRunner(ProtoCommandQueue& q, uint32_t timeoutMs = 10000)
        : q_(q), timeoutUs_(uint64_t(timeoutMs) * 1000ull) {}

    bool busy() const { return active_; }

    // Взять следующую команду из очереди, если ничего не ждём. true — в out
    // первый ASDU, его надо послать.
    bool next(Asdu& out, uint8_t originator, uint64_t nowUs);

    // Пришёл ASDU командного типа. true — это ответ на нашу команду; если
    // haveSend, надо послать send (исполнение после подтверждённого выбора).
    bool onReply(const Asdu& a, Asdu& send, bool& haveSend, uint64_t nowUs);

    // Проверить время. Возвращает true, если команда только что сорвалась.
    bool tick(uint64_t nowUs);

    // Связь кончилась: и текущую команду, и всю очередь — отказом.
    void abort(const std::string& why);

private:
    Asdu make(bool select) const;
    void finish(int state, const std::string& text);

    ProtoCommandQueue& q_;
    uint64_t     timeoutUs_;
    bool         active_ = false;
    bool         selecting_ = false;     // ждём подтверждения выбора
    ProtoCommand cur_;
    uint8_t      originator_ = 0;
    uint64_t     deadlineUs_ = 0;

    // Последняя подтверждённая команда — чтобы поймать её ACT_TERM и сказать
    // «выполнено», а не только «принято».
    int          lastId_ = 0;
    uint8_t      lastType_ = 0;
    uint32_t     lastIoa_ = 0;
    uint64_t     lastUntilUs_ = 0;
};

}  // namespace iec
}  // namespace mb
