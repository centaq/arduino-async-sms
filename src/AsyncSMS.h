#ifndef _AsyncSMS_h
#define _AsyncSMS_h

#include <Arduino.h>
#include <inttypes.h>
#include <Timers.h>
#include <HardwareSerial.h>
#include <SoftwareSerial.h>

#define SMS_SEND_MSG_LEN 160
#define SMS_SEND_QUEUE_LENGTH 4
#define SMS_RETRY_COUNT 2
#define GSM_CMD_QUEUE_LEN 16

#define PHONE_NUMBER_LEN 13

#define RECEIVED_MESSAGE_MAX_LENGTH 240
#define RECEIVED_SMS_MAX_LENGTH 200

#define SMS_WAITING_FOR_CMD_RESPONSE_TIMEOUT 15000
// The network may need much longer to confirm the message than to answer a simple command
#define SMS_WAITING_FOR_SEND_CONFIRMATION_TIMEOUT 60000

// Values reported by smsStatusChanged
#define SMS_STATUS_QUEUED 2
#define SMS_STATUS_SENDING 3
#define SMS_STATUS_SENT 10			// accepted by the network, it does not mean delivered
#define SMS_STATUS_FAILED 20
#define SMS_STATUS_UNCONFIRMED 21	// text was passed to the modem, but it never confirmed sending
#define SMS_STATUS_REJECTED 22		// sending queue is full

#define REGISTRATION_ERROR_CHECKS 5

//#define ASYNC_SMS_DEBUG_MODE

class AsyncSMS
{
private:
	enum class SMSParseStageEnum {
		WaitingForNumber,
		ParsingNumber,
		WaitingForAlpha,
		ParsingAlpha,
		WaitingForDateTime,
		ParsingDateTime,
		WaitingForData,
		WaitingForData2,
		ParsingData
	};
	enum class SMSSendingStageEnum {
		Idle,
		Starting,
		SendingText,
		Finishing
	};
	
	struct SmsQueueItem {
		char number[PHONE_NUMBER_LEN];
		char message[SMS_SEND_MSG_LEN];
		uint8_t id;
		uint8_t recipient;
	};
	
	Stream *_gsm;
	HardwareSerial *_hardwareSerial;
	bool _withSerialInit;
	uint32_t _baudRate;
	bool _autoStateRefresh;
  
    char _receivedMessage[RECEIVED_MESSAGE_MAX_LENGTH];
    uint16_t _receivedMessageIndex = 0;
	
	SmsQueueItem _smsSendQueue[SMS_SEND_QUEUE_LENGTH];
	uint8_t _smsSendQueueBeginIndex = 0;
	uint8_t _smsSendQueueEndIndex = 0;
	uint8_t _smsSendQueueCount = 0;
	SMSSendingStageEnum _sendingStage = SMSSendingStageEnum::Idle;
	uint8_t _smsSendRetry = 0;
	bool _smsUnconfirmed = false;
  
    Timers _receivingMessageTimer;
    Timers _waitingForResponseTimer;
    Timers _stateRefreshTimer;
	
	bool _waitingForResponse;
	bool _receiving;
	String _cmdQueue[GSM_CMD_QUEUE_LEN];
	uint8_t _cmdQueueStart;
	uint8_t _cmdQueueEnd;
	
	uint8_t _state[4];
	uint8_t _resValues[4];
	uint8_t _registrationErrorsCount;

	void reinitGSMModuleConnection();
	
	void enqueue(String cmd);
	void enqueueWithoutNewLine(String cmd);
	String dequeue();
	bool queueAvailable();
	
	bool checkFunctionResult(String toCheck);
	bool hasLine(const char *prefix, bool skipReceivedSMS);
	bool isNewSMS();
	bool isSMSSend();
	bool isOK();
	bool isError();
	String getResultParameter(String cmd);
	uint8_t parseResultValues(String res);
	void handleCommandResponse();
	void parseSMS();
	void checkRegistrationState(uint8_t registrationEnabledState, uint8_t registrationState);
	
	void cancelSendingAndRetry();
	void retrySMSSend();
	void startSMSSending();
	void finishSMSSending(uint8_t status);
	bool processSMSSending();
	void notifyStatus(const SmsQueueItem &item, uint8_t status, uint8_t attempts);
	void clearSMSBuffer();
	void waitForResponse(uint32_t timeout = SMS_WAITING_FOR_CMD_RESPONSE_TIMEOUT);
	
	uint16_t findLineBreak(char *_msg, uint16_t len);
	
	void log(const char *msg);
	void log(String msg);
	
	AsyncSMS(Stream *gsm, uint32_t baudRate, bool autoStateRefresh, bool withSerialInit);
public:
	AsyncSMS(SoftwareSerial *gsm) : AsyncSMS(gsm, 0, false, false) { }
	AsyncSMS(SoftwareSerial *gsm, bool autoStateRefresh) : AsyncSMS(gsm, 0, autoStateRefresh, false) { }

	AsyncSMS(HardwareSerial *gsm) : AsyncSMS(gsm, false) { }
	AsyncSMS(HardwareSerial *gsm, uint32_t baudRate) : AsyncSMS(gsm, baudRate, false) { }
	AsyncSMS(HardwareSerial *gsm, uint32_t baudRate, bool autoStateRefresh) : AsyncSMS(gsm, baudRate, autoStateRefresh, true) {
		_hardwareSerial = gsm;
	}
	
	void init();
	void send(String number, const char *message, uint8_t len);
	// id and recipient are only passed back to smsStatusChanged. Returns false if the queue is full
	bool send(String number, const char *message, uint8_t len, uint8_t id, uint8_t recipient);
	void process();
	void deleteAllSMS();
	uint8_t fillState(uint8_t index, uint8_t* state);
	
	void (*smsReceived)(char * number, char * message);
	void (*smsReceivedWithDate)(char * number, char * message, char * dt);
	void (*smsStatusChanged)(uint8_t id, uint8_t recipient, uint8_t status, uint8_t attempts) = NULL;
	void (*logger)(const char *msg);
};

#endif
