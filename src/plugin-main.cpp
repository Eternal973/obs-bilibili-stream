#include <obs-data.h>
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <QMainWindow>
#include <QDesktopServices>
#include <QUrl>
#include "ui/menu_manager.hpp"
#include "ui/dialog_factory.hpp"
#include "core/config_manager.hpp"
#include "core/qr_generator.hpp"
#include "bilibili_api.hpp"
#include "plugin_utils.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

class BilibiliStreamPlugin : public QObject {
	Q_OBJECT
	friend void OnStreamingEvent(enum obs_frontend_event, void*);
public:
	explicit BilibiliStreamPlugin(QMainWindow *parent);
	~BilibiliStreamPlugin();

private slots:
	void onScanQrcode();
	void onStreamToggle();
	void onOpenRoom();
	void onUpdateRoomInfo();

private:
	void updateLoginStatus();
	void openLiveRoom();

	Core::ConfigManager m_config;
	UI::MenuManager *m_menu;
};

void SetOBSStreamCredentials(const std::string &server, const std::string &key)
{
    char *profile_path = obs_frontend_get_current_profile_path();
    if (!profile_path) {
        blog(LOG_ERROR, "[obs-bilibili-plugin] 无法获取当前配置路径");
        return;
    }

    std::string service_file = std::string(profile_path) + "/service.json";
    bfree(profile_path);

    obs_data_t *service_data = obs_data_create_from_json_file(service_file.c_str());
    if (!service_data) {
        service_data = obs_data_create();
        obs_data_set_string(service_data, "type", "rtmp_custom");
    }

    obs_data_t *settings = obs_data_get_obj(service_data, "settings");
    if (!settings) {
        settings = obs_data_create();
    }

    obs_data_set_string(settings, "server", server.c_str());
    obs_data_set_string(settings, "key", key.c_str());
    obs_data_set_bool(settings, "use_auth", false);
    obs_data_set_bool(settings, "bwtest", false);

    obs_data_set_obj(service_data, "settings", settings);

    if (!obs_data_save_json_safe(service_data, service_file.c_str(), "tmp", "bak")) {
        blog(LOG_ERROR, "[obs-bilibili-plugin] 保存 service.json 失败");
        obs_data_release(settings);
        obs_data_release(service_data);
        return;
    }

    obs_data_release(settings);
    obs_data_release(service_data);
    blog(LOG_INFO, "[obs-bilibili-plugin] service.json 已更新");

    // 获取当前 Profile 名称和所有 Profile 列表
    char **profile_names = obs_frontend_get_profiles();
    const char *current_profile = obs_frontend_get_current_profile();
    
    if (profile_names && current_profile) {
        const char *temp_profile = nullptr;
        for (int i = 0; profile_names[i] != nullptr; i++) {
            if (strcmp(profile_names[i], current_profile) != 0) {
                temp_profile = profile_names[i];
                break;
            }
        }
        
        if (temp_profile) {
            obs_frontend_set_current_profile(temp_profile);
            obs_frontend_set_current_profile(current_profile);
            blog(LOG_INFO, "[obs-bilibili-plugin] 通过切换 Profile 触发了配置重载");
        } else {
            blog(LOG_WARNING, "[obs-bilibili-plugin] 只有一个 Profile，无法通过切换重载配置，可能需要手动重启 OBS 或重新打开设置窗口");
        }
    }
    
    // 释放 Profile 列表内存
    if (profile_names) {
        for (int i = 0; profile_names[i] != nullptr; i++) {
            bfree(profile_names[i]);
        }
        bfree(profile_names);
    }
}

BilibiliStreamPlugin::BilibiliStreamPlugin(QMainWindow *parent)
	: QObject(nullptr), m_menu(new UI::MenuManager(parent->menuBar(), this))
{
	m_config.load();

	connect(m_menu, &UI::MenuManager::scanQrcodeClicked, this, &BilibiliStreamPlugin::onScanQrcode);
	connect(m_menu, &UI::MenuManager::streamToggleClicked, this, &BilibiliStreamPlugin::onStreamToggle);
	connect(m_menu, &UI::MenuManager::openRoomClicked, this, &BilibiliStreamPlugin::onOpenRoom);
	connect(m_menu, &UI::MenuManager::updateRoomInfoClicked, this, &BilibiliStreamPlugin::onUpdateRoomInfo);

	auto &cfg = m_config.config();
	if (!cfg.cookies.empty()) {
		std::string message;
		if (Bili::BiliApi::checkLoginStatus(cfg.cookies, message, cfg.mid)) {
			cfg.login_status = true;
			std::string newRoomId, newCsrfToken;
			if (Bili::BiliApi::getRoomIdAndCsrf(cfg.cookies, newRoomId, newCsrfToken, message)) {
				cfg.room_id = newRoomId;
				cfg.csrf_token = newCsrfToken;
				m_config.save();
			}
		}
	}

	updateLoginStatus();
	if (cfg.streaming) {
		m_menu->actions().streamToggle->setText("停止直播");
	}
}

BilibiliStreamPlugin::~BilibiliStreamPlugin()
{
	obs_log(LOG_DEBUG, "释放 BilibiliStreamPlugin 资源");
}

void BilibiliStreamPlugin::updateLoginStatus()
{
	auto &cfg = m_config.config();
	m_menu->actions().loginStatus->setText(cfg.login_status ? "登录状态: 已登录" : "登录状态: 未登录");
	m_menu->actions().loginStatus->setChecked(cfg.login_status);
}

void BilibiliStreamPlugin::openLiveRoom()
{
	auto &cfg = m_config.config();
	if (cfg.room_id.empty()) {
		UI::DialogFactory::message(QString::fromUtf8("room_id 为空，请先登录或更新直播间信息"), "消息");
		return;
	}
	const QString url = QString("https://live.bilibili.com/%1").arg(QString::fromStdString(cfg.room_id));
	if (!QDesktopServices::openUrl(QUrl(url))) {
		UI::DialogFactory::message(QStringLiteral("无法打开浏览器，请手动访问：\n") + url, "消息");
	}
}

void BilibiliStreamPlugin::onOpenRoom()
{
	openLiveRoom();
}

void BilibiliStreamPlugin::onScanQrcode()
{
	auto &cfg = m_config.config();
	std::string qrData, qrKey, message;
	if (!Bili::BiliApi::getQrCode(cfg.cookies, qrData, qrKey, message)) {
		obs_log(LOG_ERROR, "获取二维码失败");
		UI::DialogFactory::message(QString::fromUtf8(message), "消息");
		return;
	}

	auto parent = (QWidget *)obs_frontend_get_main_window();
	UI::DialogFactory::qrLogin(parent, qrData, qrKey, [this, &cfg](const std::string &cookies) {
		std::string msg;
		cfg.cookies = cookies;
		cfg.login_status = Bili::BiliApi::checkLoginStatus(cfg.cookies, msg, cfg.mid);
		updateLoginStatus();

		std::string newRoomId, newCsrfToken;
		if (Bili::BiliApi::getRoomIdAndCsrf(cfg.cookies, newRoomId, newCsrfToken, msg)) {
			cfg.room_id = newRoomId;
			cfg.csrf_token = newCsrfToken;
		}
		m_config.save();
	});
}

void BilibiliStreamPlugin::onStreamToggle()
{
	auto &cfg = m_config.config();
	std::string message;

	if (cfg.streaming) {
		if (Bili::BiliApi::stopLive(cfg, message)) {
			m_menu->actions().streamToggle->setText("开始直播");
			cfg.streaming = false;
			m_config.save();
			obs_frontend_streaming_stop();
		} else {
			UI::DialogFactory::message(QString::fromUtf8(message), "消息");
		}
	} else if (!cfg.area_id) {
		UI::DialogFactory::message(QString::fromUtf8("请更新直播间分区"), "消息");
	} else {
		std::string rtmpAddr, rtmpCode, faceQr;
		if (Bili::BiliApi::startLive(cfg, rtmpAddr, rtmpCode, message, faceQr, cfg.mid)) {
			m_menu->actions().streamToggle->setText("停止直播");
			cfg.streaming = true;
			cfg.rtmp_addr = rtmpAddr;
			cfg.rtmp_code = rtmpCode;
			m_config.save();
			SetOBSStreamCredentials(rtmpAddr, rtmpCode);
            obs_frontend_streaming_start();
		} else {
			if (!faceQr.empty()) {
				UI::DialogFactory::faceAuth((QWidget *)obs_frontend_get_main_window(), faceQr);
			} else {
				UI::DialogFactory::message(QString::fromUtf8(message.c_str()), "开播失败");
			}
		}
	}
}

void BilibiliStreamPlugin::onUpdateRoomInfo()
{
	auto &cfg = m_config.config();
	auto parent = (QWidget *)obs_frontend_get_main_window();

	UI::DialogFactory::roomSettings(parent, cfg.room_id, cfg.title, cfg.area_id, cfg.part_id,
					[this, &cfg](const std::string &title, int areaId, int partId) {
						std::string message;
						if (!title.empty() && Bili::BiliApi::updateRoomInfo(cfg, title, message)) {
							cfg.title = title;
							m_config.save();
							UI::DialogFactory::message(QString::fromUtf8("直播间标题已更新"), "消息");
						}
						if (areaId != cfg.area_id || partId != cfg.part_id) {
							cfg.part_id = partId;
							cfg.area_id = areaId;
							m_config.save();
							UI::DialogFactory::message(QString::fromUtf8("直播间分区已更新"), "消息");
						}
					});
}

static BilibiliStreamPlugin *plugin = nullptr;

void OnStreamingEvent(enum obs_frontend_event event, void *private_data)
{
    auto *plugin = static_cast<BilibiliStreamPlugin*>(private_data);
    if (!plugin) return;

    if (event == OBS_FRONTEND_EVENT_STREAMING_STOPPING) {
        auto &cfg = plugin->m_config.config();
        
        if (cfg.streaming) {
            std::string message;
            if (Bili::BiliApi::stopLive(cfg, message)) {
                obs_log(LOG_INFO, "[obs-bilibili-plugin] B站直播间已成功关闭");
            } else {
                obs_log(LOG_WARNING, "[obs-bilibili-plugin] B站直播间关闭失败: %s", message.c_str());
            }
            
            cfg.streaming = false;
            plugin->m_config.save();
			if (plugin->m_menu) {
                plugin->m_menu->actions().streamToggle->setText("开始直播");
            }
        }
    }
}

bool obs_module_load(void)
{
	Bili::BiliApi::init();
	auto mainWindow = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	if (!mainWindow)
		return false;
	plugin = new BilibiliStreamPlugin(mainWindow);

	obs_frontend_add_event_callback(OnStreamingEvent, plugin);
	
	obs_log(LOG_INFO, "插件加载成功");
	return true;
}

void obs_module_unload(void)
{
    obs_frontend_remove_event_callback(OnStreamingEvent, plugin);
	Bili::BiliApi::cleanup();
	delete plugin;
	plugin = nullptr;
	obs_log(LOG_INFO, "插件已卸载");
}

#include "plugin-main.moc"
