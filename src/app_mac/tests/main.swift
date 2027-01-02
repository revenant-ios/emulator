import AppKit

let application = NSApplication.shared
application.setActivationPolicy(.prohibited)

let suites: [(name: String, run: () -> Void)] = [
    ("application list order", testApplicationListOrder),
    ("downloads", testDownloads),
    ("thumbnail feed", testThumbnailFeed),
    ("delete app", testDeleteApp),
    ("new session keyboard", testNewSessionKeyboard),
    ("session link", testSessionLink),
]

for suite in suites {
    suite.run()
}

print("\(Checks.count) checks, \(Checks.failures.count) failures")
for failure in Checks.failures {
    print(failure)
}
exit(Checks.failures.isEmpty ? 0 : 1)
