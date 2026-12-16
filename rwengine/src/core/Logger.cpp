#include <core/Logger.hpp>

#include <algorithm>
#include <iostream>
#include <map>

#ifdef RW_TANMATSU
#include <esp_log.h>
#endif

void Logger::log(const std::string& component, Logger::MessageSeverity severity,
                 const std::string& message) {
    LogMessage m{component, severity, message};

    for (MessageReceiver* r : receivers) {
        r->messageReceived(m);
    }
}

void Logger::addReceiver(Logger::MessageReceiver* out) {
    receivers.push_back(out);
}

void Logger::removeReceiver(Logger::MessageReceiver* out) {
    receivers.erase(std::remove(receivers.begin(), receivers.end(), out),
                    receivers.end());
}

void Logger::error(const std::string& component, const std::string& message) {
    log(component, Logger::Error, message);
}

void Logger::info(const std::string& component, const std::string& message) {
    log(component, Logger::Info, message);
}

void Logger::warning(const std::string& component, const std::string& message) {
    log(component, Logger::Warning, message);
}

void Logger::verbose(const std::string& component, const std::string& message) {
    log(component, Logger::Verbose, message);
}

void StdOutReceiver::messageReceived(const Logger::LogMessage& message) {
#ifdef RW_TANMATSU
    // std::cout keeps the console as it was at start-up. ESP-IDF's log also
    // goes to the SD card, and there it survives a crash.
    const bool bad = message.severity == Logger::Error;
    const bool odd = message.severity == Logger::Warning;
    ESP_LOG_LEVEL(bad ? ESP_LOG_ERROR : odd ? ESP_LOG_WARN : ESP_LOG_INFO,
                  "openrw", "[%s] %s", message.component.c_str(),
                  message.message.c_str());
#else
    std::cout << Logger::messageSeverityName[message.severity] << " ["
              << message.component << "] " << message.message << '\n';
#endif
}
