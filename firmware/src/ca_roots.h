// Trust anchor of the K2U MQTT broker (k2u.uz:8883): the platform's own root CA
// (04_software/k2u-mqtt-pki/ca.crt, EC P-256, valid to 2046). Public certificate.
// The broker certificate (CN/SAN k2u.uz, 178.105.41.164) is issued by this CA.
#pragma once
static const char CA_ROOTS[] =
  "-----BEGIN CERTIFICATE-----\n"
  "MIIBtzCCAV2gAwIBAgIUITD5NcnHt0a5FToN0145hU7nDO8wCgYIKoZIzj0EAwIw\n"
  "KTEMMAoGA1UECgwDSzJVMRkwFwYDVQQDDBBLMlUgTVFUVCBSb290IENBMB4XDTI2\n"
  "MTExOTA2NTEyMloXDTQ2MTExNDA2NTEyMlowKTEMMAoGA1UECgwDSzJVMRkwFwYD\n"
  "VQQDDBBLMlUgTVFUVCBSb290IENBMFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE\n"
  "9huvolcKOJAdxQNtRQ0pFglpoqX6USEcZh8zyQGav7kf/CeqVhSyUCYsuDrKtPVq\n"
  "15aGVPmV6LHpebePR4vq76NjMGEwHQYDVR0OBBYEFMlQdgugNXaQ2PuY/KbqNGeE\n"
  "t3zvMB8GA1UdIwQYMBaAFMlQdgugNXaQ2PuY/KbqNGeEt3zvMA8GA1UdEwEB/wQF\n"
  "MAMBAf8wDgYDVR0PAQH/BAQDAgEGMAoGCCqGSM49BAMCA0gAMEUCIF79oz0KnpL2\n"
  "HFJevqtweiiXuNwvisOLsSkspFmlkSJ/AiEA/qQ2NSLl4ppYNW+U9Z5WHBMjKTVZ\n"
  "xBzu9n3YcU2540E=\n"
  "-----END CERTIFICATE-----\n"
  ;
