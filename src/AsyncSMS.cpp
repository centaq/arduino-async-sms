#include "AsyncSMS.h"

AsyncSMS::AsyncSMS(Stream *gsm, uint32_t baudRate, bool autoStateRefresh, bool withSerialInit) {
	_gsm = gsm;
	_baudRate = baudRate;
	_autoStateRefresh = autoStateRefresh;
	_withSerialInit = withSerialInit;
}

void AsyncSMS::init() {
	if (_withSerialInit && _hardwareSerial != NULL) {
		_hardwareSerial->begin(_baudRate);
	}
	while(!_gsm) {}
	
	reinitGSMModuleConnection();
	#ifdef ASYNC_SMS_DEBUG_MODE
	enqueue("AT+CPIN?");
	enqueue("AT+GSN=?");
	enqueue("AT+GSN");
	enqueue("AT+CCID");
	enqueue("AT+CNUM=?");
	enqueue("AT+CNUM");
	enqueue("AT+COPS=?");
	#endif
}

void AsyncSMS::reinitGSMModuleConnection() {
	_stateRefreshTimer.stop();
	enqueue("AT");
	enqueue("AT+CMGF=1");
	enqueue("AT+CNMI=1,2,0,0,0");
	enqueue("AT+CREG=1");
	enqueue("ATE0");
	if (_autoStateRefresh) {
		_stateRefreshTimer.start(5000);
	}
	_registrationErrorsCount = 0;
}

void AsyncSMS::send(String number, const char *message, uint8_t len) {
	send(number, message, len, 0, 0);
}

bool AsyncSMS::send(String number, const char *message, uint8_t len, uint8_t id, uint8_t recipient) {
	SmsQueueItem &item = _smsSendQueue[_smsSendQueueEndIndex];
	if (_smsSendQueueCount >= SMS_SEND_QUEUE_LENGTH) {
		log("SMS queue full");
		if (smsStatusChanged)
			smsStatusChanged(id, recipient, SMS_STATUS_REJECTED, 0);
		return false;
	}

	uint8_t maxLen = len;
	if (maxLen > SMS_SEND_MSG_LEN - 1) {
		maxLen = SMS_SEND_MSG_LEN - 1;
	}
	strncpy(item.number, number.c_str(), PHONE_NUMBER_LEN - 1);
	item.number[PHONE_NUMBER_LEN - 1] = '\0';
	strncpy(item.message, message, maxLen);
	item.message[maxLen] = '\0';
	item.id = id;
	item.recipient = recipient;
	
	_smsSendQueueEndIndex++;
	if (_smsSendQueueEndIndex == SMS_SEND_QUEUE_LENGTH)
		_smsSendQueueEndIndex = 0;
	_smsSendQueueCount++;

	notifyStatus(item, SMS_STATUS_QUEUED, 0);
	return true;
}

void AsyncSMS::process() {
	if (!_receiving && !_waitingForResponse) {
		if (queueAvailable()) {
			waitForResponse();
			
			String cmd = dequeue();
			
			#ifdef ASYNC_SMS_DEBUG_MODE
			Serial.println("deque occurred");
			Serial.println(cmd);
			Serial.println(_cmdQueueStart);
			#endif
			_gsm->write(cmd.c_str());
		} else if (_smsSendQueueCount > 0) {
			startSMSSending();
		}
	}

	while(_gsm->available()) {
		if (!_receiving) {
			_receivingMessageTimer.start(100);
			_receivedMessageIndex = 0;
			_receiving = true;
		} else {
			_receivingMessageTimer.restart();
		}
		char tmp = _gsm->read();

		if (_receivedMessageIndex >= RECEIVED_MESSAGE_MAX_LENGTH) {
			log("RECEIVED MESSAGE MAX LENGTH EXCEEDED");
		} else {
			_receivedMessage[_receivedMessageIndex++] = tmp;
		}
	}
  
	if (_receivingMessageTimer.available()) {
		_receivingMessageTimer.stop();
		_receiving = false;
		
		#ifdef ASYNC_SMS_DEBUG_MODE
		Serial.println(_receivedMessageIndex);
		for (uint16_t i = 0 ; i < _receivedMessageIndex ; i ++){
			Serial.print(_receivedMessage[i]);
			Serial.print(" ");
		}
		Serial.println("");
		#endif
		
		if (_waitingForResponse) {
			if (_sendingStage != SMSSendingStageEnum::Idle) {
				// Anything unrelated to sending (e.g. an incoming SMS) is not a response, keep waiting
				if (processSMSSending())
					handleCommandResponse();
			} else {
				_waitingForResponseTimer.stop();
				_waitingForResponse = false;
				handleCommandResponse();
			}
		}
		if (isNewSMS()) {
			log("SMS received");
			parseSMS();
		}
		clearSMSBuffer();
	}
	if (!_receiving && _waitingForResponseTimer.available()) {
		_waitingForResponseTimer.stop();
		_waitingForResponse = false;
		log("Waiting for Response Timeout");
		
		cancelSendingAndRetry();
	}
	if (_stateRefreshTimer.available()) {
		// Refreshing must not delay messages nor overflow the queue when the modem is not responding
		if (!queueAvailable() && _smsSendQueueCount == 0) {
			enqueue("AT+CREG?");
			enqueue("AT+CSQ");
		}
		_stateRefreshTimer.restart();
	}
}

void AsyncSMS::startSMSSending() {
	waitForResponse();
	_sendingStage = SMSSendingStageEnum::Starting;
	notifyStatus(_smsSendQueue[_smsSendQueueBeginIndex], SMS_STATUS_SENDING, _smsSendRetry + 1);
	_gsm->write("AT+CMGF=1\n");
}

// Returns false if received data is not a response to the current sending stage
bool AsyncSMS::processSMSSending() {
	if (_sendingStage == SMSSendingStageEnum::Starting) {
		if (_smsUnconfirmed && isSMSSend()) {
			// Late confirmation of the previous attempt, do not send the message again
			finishSMSSending(SMS_STATUS_SENT);
			return true;
		}
		if (hasLine("OK", true)) {
			waitForResponse();
			_sendingStage = SMSSendingStageEnum::SendingText;
			log("Sending SMS");
			log(_smsSendQueue[_smsSendQueueBeginIndex].number);
			log(_smsSendQueue[_smsSendQueueBeginIndex].message);
			_gsm->write("AT+CMGS=\"");
			_gsm->write(_smsSendQueue[_smsSendQueueBeginIndex].number);
			_gsm->write("\"\r");
			_gsm->write(_smsSendQueue[_smsSendQueueBeginIndex].message);
			return true;
		}
	} else if (_sendingStage == SMSSendingStageEnum::SendingText) {
		if (hasLine(">", true)) {
			waitForResponse(SMS_WAITING_FOR_SEND_CONFIRMATION_TIMEOUT);
			_sendingStage = SMSSendingStageEnum::Finishing;
			_gsm->write((char)26);
			_gsm->write('\n');
			return true;
		}
	} else if (_sendingStage == SMSSendingStageEnum::Finishing) {
		if (isSMSSend()) {
			finishSMSSending(SMS_STATUS_SENT);
			return true;
		}
	}
	if (isError()) {
		retrySMSSend();
		return true;
	}
	return false;
}

void AsyncSMS::finishSMSSending(uint8_t status) {
	SmsQueueItem &item = _smsSendQueue[_smsSendQueueBeginIndex];
	uint8_t attempts = _smsSendRetry + 1;

	_waitingForResponseTimer.stop();
	_waitingForResponse = false;
	_sendingStage = SMSSendingStageEnum::Idle;
	_smsSendRetry = 0;
	_smsUnconfirmed = false;

	_smsSendQueueBeginIndex++;
	if (_smsSendQueueBeginIndex == SMS_SEND_QUEUE_LENGTH)
		_smsSendQueueBeginIndex = 0;
	_smsSendQueueCount--;

	notifyStatus(item, status, attempts);
}

void AsyncSMS::retrySMSSend() {
	if (_smsSendRetry + 1 >= SMS_RETRY_COUNT) {
		log("SMS retry limit reached");
		finishSMSSending(_smsUnconfirmed ? SMS_STATUS_UNCONFIRMED : SMS_STATUS_FAILED);
		return;
	}
	log("Retrying SMS send");

	// The message is still first in the queue, so process() will start it again
	_waitingForResponseTimer.stop();
	_waitingForResponse = false;
	_sendingStage = SMSSendingStageEnum::Idle;
	_smsSendRetry++;
}

void AsyncSMS::cancelSendingAndRetry() {
    // Jesli trwa wysylanie SMS-a, ponow probe
    if (_sendingStage != SMSSendingStageEnum::Idle) {

        // Przerwij niedokonczona komende AT+CMGS,
        // jesli modem oczekuje na prompt lub tresc SMS-a
        if (_sendingStage == SMSSendingStageEnum::SendingText) {
            _gsm->write((char)27);  // ESC
        }
        // Tresc zostala przekazana, wiec SMS mogl wyjsc mimo braku potwierdzenia
        if (_sendingStage == SMSSendingStageEnum::Finishing) {
            _smsUnconfirmed = true;
        }

        retrySMSSend();
    }
}

void AsyncSMS::notifyStatus(const SmsQueueItem &item, uint8_t status, uint8_t attempts) {
	if (smsStatusChanged)
		smsStatusChanged(item.id, item.recipient, status, attempts);
}

void AsyncSMS::handleCommandResponse() {
	if (isOK())
		log("OK--");
	else if (isError()) 
		log("ERROR--");
	else if (isSMSSend()) 
		log("SMS SEND--");
	else if (checkFunctionResult("+CREG:"))  {
		log("CREG");
		String res = getResultParameter("+CREG:");
		parseResultValues(res);
		_state[0] = _resValues[0];
		_state[1] = _resValues[1];
	} else if (checkFunctionResult("+CSQ:")) {
		log("CSQ");
		String res = getResultParameter("+CSQ:");
		parseResultValues(res);
		_state[2] = _resValues[0];
		_state[3] = _resValues[1];
	} else 
		log("NIEZNNAE");
}

void AsyncSMS::checkRegistrationState(uint8_t registrationEnabledState, uint8_t registrationState) {
	if (registrationEnabledState == 0 || registrationState == 0 || registrationState == 3) {
		_registrationErrorsCount++;
		if (_registrationErrorsCount >= REGISTRATION_ERROR_CHECKS) {
			reinitGSMModuleConnection();
		}
	}
}

void AsyncSMS::deleteAllSMS() {
	enqueue("AT+CMGDA=DEL ALL");
}

bool AsyncSMS::isNewSMS() {
	return hasLine("+CMT:", false);
}

bool AsyncSMS::isSMSSend() {
	return hasLine("+CMGS:", false);
}

bool AsyncSMS::isOK() {
	return checkFunctionResult("OK") || checkFunctionResult(">");
}

bool AsyncSMS::isError() {
	return hasLine("ERROR", true) || hasLine("+CMS ERROR", true) || hasLine("+CME ERROR", true);
}

// Checks if any of received lines starts with given prefix.
// With skipReceivedSMS the content of an incoming SMS is not taken into account.
bool AsyncSMS::hasLine(const char *prefix, bool skipReceivedSMS) {
	uint16_t len = strlen(prefix);
	for (uint16_t i = 0; i < _receivedMessageIndex; i++) {
		if (i > 0 && _receivedMessage[i - 1] != 10)
			continue;
		uint16_t left = _receivedMessageIndex - i;
		if (left >= len && strncmp(&_receivedMessage[i], prefix, len) == 0)
			return true;
		if (skipReceivedSMS && left >= 5 && strncmp(&_receivedMessage[i], "+CMT:", 5) == 0)
			return false;
	}
	return false;
}

bool AsyncSMS::checkFunctionResult(String toCheck) {
	String tmp;
	uint16_t index = findLineBreak(_receivedMessage, _receivedMessageIndex);
	uint16_t border = index + toCheck.length();
	if (border > _receivedMessageIndex)
		border = _receivedMessageIndex;
	for (uint16_t i = index ; i < border; i++) {
		tmp += _receivedMessage[i]; 
	}
	return tmp == toCheck;
}

String AsyncSMS::getResultParameter(String cmd) {
	String tmp;
	uint16_t index = findLineBreak(_receivedMessage, _receivedMessageIndex);
	index += cmd.length() + 1;
	
	for (uint16_t i = index; i < _receivedMessageIndex - 1; i++) {
		if (_receivedMessage[i] == 13 && _receivedMessage[i + 1] == 10) {
			index = i + 2;
			break;
		}
		tmp += _receivedMessage[i]; 
	}
	return tmp;
}

uint8_t AsyncSMS::parseResultValues(String res) {
	uint8_t len = 0;
	
	for (uint8_t i = 0 ; res[i] != 0; i++) {
		len = i + 1;
	}
	uint8_t x = 0;
	for (uint8_t i = 0; i < 4 ; i++) {
		_resValues[i] = 0;
	}
	uint8_t val = 0;
	for (uint8_t i = 0; i < len && x < 4; i++) {
		if (res[i] == ',') {
			_resValues[x++] = val;
			val = 0;
		} else {
			val *= 10;
			val += (res[i] - '0');
		}
	}
	if (len > 0 && x < 4) {
		_resValues[x] = val; 
	}
	return x;
}

void AsyncSMS::enqueue(String cmd) {
	enqueueWithoutNewLine(cmd + "\n");
}

void AsyncSMS::enqueueWithoutNewLine(String cmd) {
	uint8_t next = _cmdQueueEnd + 1;
	if (next == GSM_CMD_QUEUE_LEN)
		next = 0;
	if (next == _cmdQueueStart) {
		log("Cmd queue full");
		return;
	}
	_cmdQueue[_cmdQueueEnd] = cmd;
	_cmdQueueEnd = next;
}

String AsyncSMS::dequeue() {
	String cmd = _cmdQueue[_cmdQueueStart++];
	if (_cmdQueueStart == GSM_CMD_QUEUE_LEN) 
		_cmdQueueStart = 0;
	return cmd;
}

bool AsyncSMS::queueAvailable() {
	return _cmdQueueStart != _cmdQueueEnd;
}

void AsyncSMS::clearSMSBuffer() {
  for (uint16_t i = 0; i < RECEIVED_MESSAGE_MAX_LENGTH; i++) {
    _receivedMessage[i] = 0;
  }
  _receivedMessageIndex = 0;
}

void AsyncSMS::parseSMS() {
	char senderNumber[PHONE_NUMBER_LEN], message[RECEIVED_SMS_MAX_LENGTH], dt[20];
	
	for (uint8_t i = 0; i < PHONE_NUMBER_LEN; i++) {
		senderNumber[i] = 0;
	}
	for (uint8_t i = 0; i < RECEIVED_SMS_MAX_LENGTH; i++) {
		message[i] = 0;
	}
	SMSParseStageEnum stage = SMSParseStageEnum::WaitingForNumber;
	uint16_t index = 0;
	for (uint16_t i = 0; i < _receivedMessageIndex - 2; i++) {
		if (_receivedMessage[i] == '"') {
			if (stage == SMSParseStageEnum::WaitingForNumber) {
				stage = SMSParseStageEnum::ParsingNumber;
				index = 0;
			} else if (stage == SMSParseStageEnum::ParsingNumber) {
				stage = SMSParseStageEnum::WaitingForAlpha;
			} else if (stage == SMSParseStageEnum::WaitingForAlpha) {
				stage = SMSParseStageEnum::ParsingAlpha;
				index = 0;
			} else if (stage == SMSParseStageEnum::ParsingAlpha) {
				stage = SMSParseStageEnum::WaitingForDateTime;
			} else if (stage == SMSParseStageEnum::WaitingForDateTime) {
				stage = SMSParseStageEnum::ParsingDateTime;
				index = 0;
			} else if (stage == SMSParseStageEnum::ParsingDateTime) {
				stage = SMSParseStageEnum::WaitingForData;
			}
		} else if (_receivedMessage[i] == 13 && stage != SMSParseStageEnum::ParsingData) {
			if (stage == SMSParseStageEnum::WaitingForData) {
				stage = SMSParseStageEnum::WaitingForData2;
			}
		} else if (_receivedMessage[i] == 10 && stage != SMSParseStageEnum::ParsingData) {
			if (stage == SMSParseStageEnum::WaitingForData2) {
				stage = SMSParseStageEnum::ParsingData;
				index = 0;
			}
		} else {
			if (stage == SMSParseStageEnum::ParsingNumber && index < 12) {
				senderNumber[index++] = _receivedMessage[i];
			} else if (stage == SMSParseStageEnum::ParsingAlpha) {
			} else if (stage == SMSParseStageEnum::ParsingDateTime && index < 20) {
				dt[index++] = _receivedMessage[i];
			} else if (stage == SMSParseStageEnum::ParsingData && index < RECEIVED_SMS_MAX_LENGTH) {
				message[index++] = _receivedMessage[i];
			}
		}
	}
	if (smsReceived)
		smsReceived(senderNumber, message);
	if (smsReceivedWithDate)
		smsReceivedWithDate(senderNumber, message, dt);
}

void AsyncSMS::log(const char *msg) {
	if (logger)
		logger(msg);
}

void AsyncSMS::log(String msg) {
	if (logger)
		logger(msg.c_str());
}

uint8_t AsyncSMS::fillState(uint8_t index, uint8_t * data) {
	for (uint8_t i = 0; i < 4; i++) {
		data[index++] = _state[i];
	}
	return index;
}

uint16_t AsyncSMS::findLineBreak(char *msg, uint16_t len) {
	for (uint16_t i = 0; i < len - 1; i++) {
		if (msg[i] == 13 && msg[i + 1] == 10) {
			return i + 2;
		}
	}
	return 0;
}

void AsyncSMS::waitForResponse(uint32_t timeout) {
    _waitingForResponse = true;
    _waitingForResponseTimer.start(timeout);
}