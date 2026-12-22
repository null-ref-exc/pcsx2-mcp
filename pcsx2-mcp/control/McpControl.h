#pragma once

#include "tools/McpTools.h"
#include "server/McpFailure.h"
#include "server/Typed.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <variant>

namespace Mcp
{
	struct InputState
	{
		std::map<std::string, double> buttons;
		std::map<std::string, double> sticks;
		bool operator==(const InputState&) const = default;
	};

	enum class BackendKind
	{
		Boot,
		Reset,
		Stop,
		ChangeDisc,
		EjectDisc,
		SetSpeed,
		SaveState,
		LoadState,
		Screenshot
	};

	struct BackendCommand
	{
		BackendKind kind;
		std::optional<std::string> path;
		std::optional<bool> flag;
		std::optional<double> speed;
		std::optional<unsigned> slot;
	};

	struct ControlBackend
	{
		using Done = std::function<void(OperationResult, std::string)>;
		virtual ~ControlBackend() = default;
		virtual VmStatus Status() = 0;
		virtual bool Running()
		{
			return Status().state == "running";
		}
		virtual std::vector<ControllerInfo> Controllers() = 0;
		virtual std::vector<SaveSlotInfo> SaveStates() = 0;
		virtual std::string CheckInput() = 0;
		virtual void ApplyInput(unsigned controller, const std::optional<InputState>& state) = 0;
		virtual void Enqueue(std::function<void()> callback) = 0;
		virtual void Pause(bool paused) = 0;
		virtual void Step(unsigned frames) = 0;
		virtual void CancelStep() = 0;
		virtual void Start(const BackendCommand& command, Done done) = 0;
		virtual void ShutdownWorkers()
		{
		}
		virtual void Detach()
		{
		}
	};

	class Control : public std::enable_shared_from_this<Control>
	{
	public:
		explicit Control(std::shared_ptr<ControlBackend> backend);
		StatusReply GetStatus();
		ToolReply<ObserveReply> Observe();
		ToolReply<OperationInfo> GetOperation(const IdArgs& args);
		OperationInfo CancelOperation(const IdArgs& args);
		CancelledReply CancelAllInputs(const ControllerArgs& args);
		StateReply Pause();
		StateReply Resume();
		OperationIdReply StepFrames(const StepArgs& args);
		OperationIdsReply SendInput(const SendInputArgs& args);
		OperationIdReply Boot(const BootArgs& args);
		OperationIdReply Reset(const RequestArgs& args);
		OperationIdReply StopVm(const StopArgs& args);
		OperationIdReply ChangeDisc(const DiscArgs& args);
		OperationIdReply EjectDisc(const RequestArgs& args);
		OperationIdReply SetSpeed(const SpeedArgs& args);
		SaveStatesReply ListSaveStates();
		OperationIdReply SaveState(const SaveArgs& args);
		OperationIdReply LoadState(const LoadArgs& args);
		void FrameBoundary();
		void InterruptStep();
		void Invalidate(const std::string& reason, bool newSession = false, int controller = -1);
		void Stop();
		void CloseAdmission();

	private:
		struct Observation;
		struct Step
		{
			uint64_t frames;
			InputState state;
		};
		struct Operation
		{
			OperationInfo info;
			std::optional<BackendCommand> command;
			std::optional<StepArgs> frameAdvance;
			std::vector<Step> steps;
			uint64_t order = 0, start = 0, elapsed = 0, duration = 0;
			unsigned controller = 0;
			bool input = false;
			std::chrono::steady_clock::time_point ended{};
		};
		struct Request
		{
			std::string fingerprint;
			std::vector<std::string> ids;
			std::chrono::steady_clock::time_point created;
		};
		std::shared_ptr<ControlBackend> m_backend;
		std::recursive_mutex m_mutex;
		std::map<std::string, Operation> m_operations;
		std::map<std::string, Request> m_requests;
		std::map<unsigned, InputState> m_applied;
		std::vector<std::weak_ptr<Observation>> m_observations;
		std::string m_prefix, m_exclusive;
		uint64_t m_serial = 0, m_frame = 0;
		std::atomic<bool> m_closed{false};
		std::string NewOperation(const std::string& kind);
		OperationIdsReply Submit(const std::vector<InputAction>& actions);
		OperationIdReply Queue(
			const std::string& kind, std::optional<BackendCommand> command, std::optional<StepArgs> frame = {});
		void Begin(const std::string& id);
		void Complete(const std::string& id, OperationResult result, std::string error);
		void Finish(Operation& operation, const char* state, const std::string& reason = {});
		OperationInfo Describe(const Operation& operation) const;
		OperationInfo Cancel(const std::string& id);
		void Recompose();
		void Activate();
		void Prune();
		void RequireVM();
		std::vector<std::string> CallIds(const char* name, const std::optional<std::string>& key,
			std::string fingerprint, const std::function<std::vector<std::string>()>& action);
		OperationIdReply CallOne(const char* name, const std::optional<std::string>& key, std::string fingerprint,
			const std::function<OperationIdReply()>& action);
		OperationIdsReply CallMany(const char* name, const std::optional<std::string>& key, std::string fingerprint,
			const std::function<OperationIdsReply()>& action);
	};
} // namespace Mcp
