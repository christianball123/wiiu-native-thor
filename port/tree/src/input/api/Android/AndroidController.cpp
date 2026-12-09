#include "input/api/Android/AndroidController.h"
#include "ControllerManager.h"


AndroidController::AndroidController(std::string_view device_descriptor, std::string_view device_name)
	: base_type(device_descriptor, device_name)
{
	m_state = ControllerManager::instance().get_state(m_uuid);
}

ControllerState AndroidController::raw_state()
{
	std::shared_lock lock{m_state->mutex};
	return m_state->inputs;
}

bool AndroidController::has_rumble()
{
	std::shared_lock lock{m_state->mutex};
	return m_state->hasRumble;
}

void AndroidController::start_rumble()
{
	if (is_connected() && !has_rumble())
	{
		return;
	}

	if (m_settings.rumble <= 0 || m_settings.rumble > 1)
	{
		return;
	}

	ControllerManager::instance().vibrate_controller(
		m_uuid,
		5000,
		static_cast<int>(255.0f * m_settings.rumble));
}

void AndroidController::stop_rumble()
{
	if (is_connected() && !has_rumble())
	{
		return;
	}

	if (m_settings.rumble <= 0)
	{
		return;
	}

	ControllerManager::instance().cancel_controller_vibration(m_uuid);
}

MotionSample AndroidController::get_motion_sample()
{
	std::shared_lock lock{m_state->mutex};
	return m_state->motionHandler.getMotionSample();
}

bool AndroidController::has_motion()
{
	std::shared_lock lock{m_state->mutex};
	return m_state->hasMotion;
}

bool AndroidController::is_connected()
{
	std::shared_lock lock{m_state->mutex};
	return m_state->isConnected;
}

std::string AndroidController::get_button_name(uint64 button) const
{
	// the frontend's button codes: SDL_GamepadButton values (face buttons by position)
	static const char* names[] = {"South (A)", "East (B)", "West (X)", "North (Y)", "Select", "Guide", "Start", "L3", "R3", "L", "R"};
	if (button < std::size(names))
		return names[button];
	return base_type::get_button_name(button);
}
