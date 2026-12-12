#include "netlib_abi.h"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace mb {
namespace netlib {

const char* retcodeText(uint8_t code) {
    switch (code) {
        case ERR_SUCCESS:           return "успешно";
        case ERR_BAD_BUFFER_LENGTH: return "недопустимая длина буфера (больше 512 байт)";
        case ERR_INVALID:           return "недопустимая команда";
        case ERR_TIMEOUT:           return "тайм-аут";
        case ERR_BUFFER_TOO_SMALL:  return "буфер приёма мал для ответа";
        case ERR_BAD_SESSION_NUM:   return "неверный номер сессии";
        case ERR_NO_RAM:            return "адаптеру не хватает памяти";
        case ERR_SESSION_CLOSED:    return "сессия закрыта удалённым узлом";
        case ERR_CANCEL:            return "команда отменена";
        case ERR_DUP_LOCAL_NAME:    return "такой путь уже открыт";
        case ERR_NAME_TABLE_FULL:   return "таблица путей заполнена (их всего восемь)";
        case ERR_ACTIVE_SESSION:    return "у пути остались незакрытые транзакции";
        case ERR_SESS_TABLE_FULL:   return "таблица сессий заполнена";
        case ERR_NO_LISTEN:         return "узел не слушает";
        case ERR_BAD_NAME_NUM:      return "недопустимый путь";
        case ERR_NO_ANSWER:         return "узел не ответил или его нет в сети";
        case ERR_NO_LOCAL_NAME:     return "путь не открыт";
        case ERR_DUPLICATE_NAME:    return "имя занято другим узлом сети";
        case ERR_BAD_DELETE:        return "путь закрыт неверно";
        case ERR_ABNORMAL_END:      return "сессия прервана";
        case ERR_NAME_ERROR:        return "в сети два узла с одинаковым именем";
        case ERR_BAD_PACKET:        return "испорченный пакет в сети";
        case ERR_CARD_BUSY:         return "адаптер занят";
        case ERR_TOO_MANY_CMDS:     return "слишком много команд в очереди";
        case ERR_BAD_CARD_NUM:      return "неверный номер адаптера";
        case ERR_CANCEL_DONE:       return "команда успела завершиться при отмене";
        case ERR_NO_CANCEL:         return "команда не отменяема";
        case ERR_BUSY:              return "команда ещё выполняется";
        default:                    return "неизвестный код возврата";
    }
}

const Api& Api::instance() {
    static const Api api;
    return api;
}

#ifdef _WIN32

Api::Api() {
    // Именно LoadLibrary, а не таблица импорта: без драйвера программа обязана
    // запускаться как ни в чём не бывало.
    HMODULE h = LoadLibraryW(L"netlib.dll");
    if (!h) {
        reason_ = "Драйвер Modbus Plus не установлен: netlib.dll не найдена";
        return;
    }
    lib_ = h;

    auto get = [h](const char* name) { return GetProcAddress(h, name); };

    open          = reinterpret_cast<PFN_ncb_open>(reinterpret_cast<void*>(get("ncb_open")));
    close         = reinterpret_cast<PFN_ncb_close>(reinterpret_cast<void*>(get("ncb_close")));
    send          = reinterpret_cast<PFN_ncb_send>(reinterpret_cast<void*>(get("ncb_send")));
    receive       = reinterpret_cast<PFN_ncb_receive>(reinterpret_cast<void*>(get("ncb_receive")));
    receiveWait   = reinterpret_cast<PFN_ncb_receive_wait>(reinterpret_cast<void*>(get("ncb_receive_wait")));
    cancel        = reinterpret_cast<PFN_ncb_cancel>(reinterpret_cast<void*>(get("ncb_cancel")));
    reset         = reinterpret_cast<PFN_ncb_reset>(reinterpret_cast<void*>(get("ncb_reset")));
    status        = reinterpret_cast<PFN_ncb_status>(reinterpret_cast<void*>(get("ncb_status")));
    setSlaveLogin = reinterpret_cast<PFN_ncb_set_slave_login>(reinterpret_cast<void*>(get("ncb_set_slave_login")));

    // Библиотека с тем же именем может оказаться чужой. Проверяем набор
    // функций целиком: половина интерфейса хуже, чем его отсутствие.
    if (!open || !close || !send || !receiveWait || !receive || !cancel || !setSlaveLogin) {
        reason_ = "netlib.dll найдена, но это не библиотека Modbus Plus: "
                  "в ней нет нужных функций";
        FreeLibrary(h);
        lib_ = nullptr;
        open = nullptr; close = nullptr; send = nullptr; receive = nullptr;
        receiveWait = nullptr; cancel = nullptr; reset = nullptr;
        status = nullptr; setSlaveLogin = nullptr;
        return;
    }

    ok_ = true;
    reason_ = "";
}

#else   // не Windows — заглушка, чтобы ядро собиралось под Linux для тестов

Api::Api() {
    reason_ = "Modbus Plus доступен только в Windows";
}

#endif

}  // namespace netlib
}  // namespace mb
