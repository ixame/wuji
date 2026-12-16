// WujiCheck: minimal unsigned test app for the wuji AppSync boot (b11b). Shows thermal state and battery; logs to the unified log.
import UIKit

final class ViewController: UIViewController {
    private let label = UILabel()
    private var timer: Timer?
    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .systemBackground
        label.numberOfLines = 0
        label.font = .monospacedSystemFont(ofSize: 22, weight: .regular)
        label.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(label)
        NSLayoutConstraint.activate([label.centerXAnchor.constraint(equalTo: view.centerXAnchor),
                                     label.centerYAnchor.constraint(equalTo: view.centerYAnchor)])
        UIDevice.current.isBatteryMonitoringEnabled = true
        NSLog("[WujiCheck] launched pid %d", getpid())
        refresh()
        timer = Timer.scheduledTimer(withTimeInterval: 5, repeats: true) { [weak self] _ in self?.refresh() }
    }
    private func refresh() {
        let thermal = ProcessInfo.processInfo.thermalState.rawValue
        let battery = UIDevice.current.batteryLevel
        let uptime = Int(ProcessInfo.processInfo.systemUptime)
        label.text = "WujiCheck\nthermal state \(thermal)\nbattery \(Int(battery * 100))%\nuptime \(uptime) s"
        NSLog("[WujiCheck] alive uptime %d thermal %d battery %.2f", uptime, thermal, battery)
    }
}

final class SceneDelegate: UIResponder, UIWindowSceneDelegate {
    var window: UIWindow?
    func scene(_ scene: UIScene, willConnectTo session: UISceneSession, options connectionOptions: UIScene.ConnectionOptions) {
        guard let windowScene = scene as? UIWindowScene else { return }
        let window = UIWindow(windowScene: windowScene)
        window.rootViewController = ViewController()
        window.makeKeyAndVisible()
        self.window = window
    }
}

final class AppDelegate: UIResponder, UIApplicationDelegate {
    func application(_ application: UIApplication, configurationForConnecting connectingSceneSession: UISceneSession,
                     options: UIScene.ConnectionOptions) -> UISceneConfiguration {
        let configuration = UISceneConfiguration(name: "Default", sessionRole: connectingSceneSession.role)
        configuration.delegateClass = SceneDelegate.self
        return configuration
    }
}

UIApplicationMain(CommandLine.argc, CommandLine.unsafeArgv, nil, NSStringFromClass(AppDelegate.self))
