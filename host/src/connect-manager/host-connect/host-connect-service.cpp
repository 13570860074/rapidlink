#include "host-connect-service.h"
#include "FSystem.h"
#include "application/application.h"
#include "event-manager/event-manager.h"
#include "task-manager/core/init-client-task.h"
#include "task-manager/core/init-host-task.h"
#include "runtime-sdk.h"
#include "envelope.h"

namespace runtime
{

	FHostConnectService::FHostConnectService() = default;

	FHostConnectService::~FHostConnectService() = default;

	void FHostConnectService::beginSyncWait()
	{
	}

	void FHostConnectService::endSyncWait()
	{
	}

	bool FHostConnectService::sendBinaryMsg(unsigned int client, const uint8_t *data, uint32_t len)
	{
		return this->sendBinaryParts(client, data, len, nullptr, 0U);
	}

	bool FHostConnectService::createFastChannel(unsigned int clientId, uint32_t envelopeVersion, std::string &channelName)
	{
		(void)clientId;
		(void)envelopeVersion;
		channelName.clear();
		return false;
	}

	bool FHostConnectService::activateFastChannel(unsigned int clientId)
	{
		(void)clientId;
		return false;
	}

	bool FHostConnectService::waitForRequest()
	{
		return false;
	}

	void FHostConnectService::handleHttpMsg(const FHttpRequest &req, FHttpResponse &resp)
	{
		pApplication->eventManager()->_emit(EEventType::kConnect_HttpMsg, &req, &resp);
	}

	bool FHostConnectService::sendInitHost(uint32_t clientId, uint32_t envelopeVersion)
	{
		FInitHostTask task;
		task.hostPort = this->port();
		task.processId = FSystem::GetCurrentProcessId();
		task.envelopeProtoVersion = envelopeVersion;
		task.hostType = pApplication->hostManager()->hostType();
		task.hostData = pApplication->hostManager()->hostData();
		if (task.hostData.size() > FTask::kMaxHostDataBytes)
		{
			return false;
		}

		const std::string payload = task.stringify();
		envelope_t envelope = {};
		envelope.version = envelopeVersion;
		envelope.type = ENVELOPE_MESSAGE_REQUEST;
		envelope.flag = FInitHostTask::kFlag;
		envelope.payloadLen = static_cast<uint32_t>(payload.size());
		envelope.payload = payload.empty() ? NULL : reinterpret_cast<const uint8_t *>(payload.data());

		uint8_t header[64];
		const uint32_t headerSize = envelope_encode_header(&envelope, header, sizeof(header));
		return headerSize != 0U &&
			   this->sendBinaryParts(
				   clientId,
				   header,
				   headerSize,
				   envelope.payload,
				   envelope.payloadLen);
	}

	void FHostConnectService::handleConnection(uint32_t clientId)
	{
		this->sendInitHost(clientId, runtime_envelope_version());
	}

	void FHostConnectService::handleDisconnected(uint32_t clientId)
	{
		if (clientId == 0U)
		{
			return;
		}
		bool bInitialized = false;
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			for (int i = static_cast<int>(this->m_clientIds.size()) - 1; i >= 0; --i)
			{
				if (clientId == this->m_clientIds[static_cast<size_t>(i)])
				{
					bInitialized = true;
					this->m_clientIds.erase(this->m_clientIds.begin() + i);
					break;
				}
			}
		}
		if (bInitialized)
		{
			this->closeFastChannel(clientId);
			pApplication->eventManager()->_emit(EEventType::kConnect_Close, static_cast<uint32_t>(clientId));
		}
	}

	void FHostConnectService::handleRecvBinaryMsg(uint32_t clientId, const uint8_t *msg, uint32_t len)
	{
		if (clientId == 0U || msg == NULL)
		{
			return;
		}

		bool bInitialized = false;
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			for (int i = static_cast<int>(this->m_clientIds.size()) - 1; i >= 0; --i)
			{
				if (clientId == this->m_clientIds[static_cast<size_t>(i)])
				{
					bInitialized = true;
					break;
				}
			}
		}

		if (bInitialized)
		{
			if (envelope_payload_flag(msg, len) == FInitClientTask::kFlag)
			{
				return;
			}
			pApplication->eventManager()->_emit(EEventType::kConnect_RecvMsg, static_cast<uint32_t>(clientId), static_cast<const uint8_t *>(msg), static_cast<uint32_t>(len));
			return;
		}

		envelope_t envelope = {};
		if (envelope_decode(msg, len, &envelope) != ENVELOPE_TRUE)
		{
			return;
		}
		FInitClientTask initClientTask;
		if (envelope.flag != FInitClientTask::kFlag ||
			!initClientTask.parse(envelope.payload, envelope.payloadLen))
		{
			this->closeClient(clientId);
			return;
		}

		if (envelope.version < runtime_envelope_version())
		{
			if (!this->sendInitHost(clientId, envelope.version))
			{
				return;
			}
		}

		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			this->m_clientIds.push_back(clientId);
		}
		pApplication->eventManager()->_emit(EEventType::kConnect_Open, static_cast<uint32_t>(clientId), static_cast<uint32_t>(envelope.version));
	}
}
