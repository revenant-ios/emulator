// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import Foundation

struct ClientError: LocalizedError {
    let message: String
    var errorDescription: String? { message }
}

protocol EmulatorCalls {
    func call(_ function: String, _ arguments: [String: Any]) throws -> Any
}

extension EmulatorCalls {
    func object(_ function: String, _ arguments: [String: Any] = [:]) throws -> [String: Any] {
        guard let object = try call(function, arguments) as? [String: Any] else {
            throw ClientError(message: "\(function) returned an unexpected reply.")
        }
        return object
    }

    func records(_ function: String, _ arguments: [String: Any] = [:]) throws -> [[String: Any]] {
        guard let records = try call(function, arguments) as? [[String: Any]] else {
            throw ClientError(message: "\(function) returned an unexpected reply.")
        }
        return records
    }
}

struct ClientCalls: EmulatorCalls {
    func call(_ function: String, _ arguments: [String: Any]) throws -> Any {
        try Client.call(function, arguments)
    }
}

enum Client {
    static func call(_ function: String, _ arguments: [String: Any] = [:]) throws -> Any {
        let input = try JSONSerialization.data(withJSONObject: arguments)
        guard let pointer = rc_call(function, String(decoding: input, as: UTF8.self)) else {
            throw ClientError(message: "The client library returned no reply to \(function).")
        }
        defer { rc_free(pointer) }
        let output = Data(String(cString: pointer).utf8)
        let reply = try JSONSerialization.jsonObject(with: output, options: [.fragmentsAllowed])
        if let object = reply as? [String: Any], let message = object["error"] as? String, !message.isEmpty {
            throw ClientError(message: message)
        }
        return reply
    }

    static func object(_ function: String, _ arguments: [String: Any] = [:]) throws -> [String: Any] {
        try ClientCalls().object(function, arguments)
    }

    static func records(_ function: String, _ arguments: [String: Any] = [:]) throws -> [[String: Any]] {
        try ClientCalls().records(function, arguments)
    }

    static func strings(_ function: String, _ arguments: [String: Any] = [:]) throws -> [String] {
        guard let strings = try call(function, arguments) as? [String] else {
            throw ClientError(message: "\(function) returned an unexpected reply.")
        }
        return strings
    }
}

extension Dictionary where Key == String, Value == Any {
    func text(_ key: String) -> String? { self[key] as? String }
    func number(_ key: String) -> Double? { (self[key] as? NSNumber)?.doubleValue }
    func flag(_ key: String) -> Bool? { (self[key] as? NSNumber)?.boolValue }
    func strings(_ key: String) -> [String] { self[key] as? [String] ?? [] }
}
