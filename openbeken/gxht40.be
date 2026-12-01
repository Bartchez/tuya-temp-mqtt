# Sterownik GXHT40 / SHT40 + F&Home MQTT Discovery dla OpenBK7238 (Barex TH01 / T1-CHL)
# Piny: SCL = P24, SDA = P17, adres I2C = 0x44
# Struktura MQTT: F&Home v6.2 (homeassistant/sensor/fhome_...)

var DEV_KEY = "barex_th01_c8478c428848"
var DEV_UID = "fhome_" + DEV_KEY
var DEV_IP = "192.168.1.149"

def crc8_sht(b0, b1)
  var crc = 0xFF
  var arr = [b0, b1]
  for i: 0..1
    crc = crc ^ arr[i]
    for bit: 0..7
      if (crc & 0x80) != 0
        crc = ((crc << 1) ^ 0x31) & 0xFF
      else
        crc = (crc << 1) & 0xFF
      end
    end
  end
  return crc
end

def mq_pub_val(topic, val)
  runCmd("publish " + topic + " " + val + " 1")
end

def mq_pub_json(topic, payload)
  runCmd("publish " + topic + " \"" + payload + "\" 1")
end

def send_fhome_discovery()
  var q = "\\\""
  var dev = q + "device" + q + ":{" + q + "identifiers" + q + ":[" + q + "fhome_var_" + DEV_KEY + q + "]," + q + "name" + q + ":" + q + "Barex TH01" + q + "," + q + "manufacturer" + q + ":" + q + "F&F Filipowski Sp. k." + q + "," + q + "model" + q + ":" + q + "mh-developer" + q + "}"

  var t_id = DEV_UID + "_temperatura"
  var t_cfg = "{" + q + "name" + q + ":" + q + "1. Temperatura" + q + "," + q + "unique_id" + q + ":" + q + t_id + q + "," + q + "state_topic" + q + ":" + q + "homeassistant/sensor/" + t_id + "/state" + q + "," + q + "unit_of_measurement" + q + ":" + q + "\xC2\xB0C" + q + "," + q + "device_class" + q + ":" + q + "temperature" + q + "," + dev + "}"
  mq_pub_json("homeassistant/sensor/" + t_id + "/config", t_cfg)
  rtosDelayMs(100)

  var h_id = DEV_UID + "_wilgotnosc"
  var h_cfg = "{" + q + "name" + q + ":" + q + "2. Wilgotnosc" + q + "," + q + "unique_id" + q + ":" + q + h_id + q + "," + q + "state_topic" + q + ":" + q + "homeassistant/sensor/" + h_id + "/state" + q + "," + q + "unit_of_measurement" + q + ":" + q + "%" + q + "," + q + "device_class" + q + ":" + q + "humidity" + q + "," + dev + "}"
  mq_pub_json("homeassistant/sensor/" + h_id + "/config", h_cfg)
  rtosDelayMs(100)

  var i_id = DEV_UID + "_ip"
  var i_cfg = "{" + q + "name" + q + ":" + q + "3. Adres IP" + q + "," + q + "unique_id" + q + ":" + q + i_id + q + "," + q + "state_topic" + q + ":" + q + "homeassistant/sensor/" + i_id + "/state" + q + "," + dev + "}"
  mq_pub_json("homeassistant/sensor/" + i_id + "/config", i_cfg)
  rtosDelayMs(100)
  mq_pub_val("homeassistant/sensor/" + i_id + "/state", DEV_IP)
end

def read_gxht40()
  var w = Wire(24, 17, 0x44)
  w.start(false)
  w.write(0xFD)
  w.stop()
  rtosDelayMs(15)
  w.start(true)
  var d = w.read_bytes(6)
  w.stop()
  if size(d) == 6
    if crc8_sht(d[0], d[1]) == d[2] && crc8_sht(d[3], d[4]) == d[5]
      var rawT = (d[0] << 8) | d[1]
      var rawH = (d[3] << 8) | d[4]
      var temp10 = int((-45.0 + 175.0 * rawT / 65535.0) * 10.0 + 0.5)
      var hum = int(-6.0 + 125.0 * rawH / 65535.0 + 0.5)
      if hum < 0 hum = 0 end
      if hum > 100 hum = 100 end
      setChannel(1, temp10)
      setChannel(2, hum)
      var t_whole = temp10 / 10
      var t_frac = temp10 % 10
      if t_frac < 0 t_frac = -t_frac end
      var t_str = str(t_whole) + "." + str(t_frac)
      mq_pub_val("homeassistant/sensor/" + DEV_UID + "_temperatura/state", t_str)
      rtosDelayMs(50)
      mq_pub_val("homeassistant/sensor/" + DEV_UID + "_wilgotnosc/state", str(hum))
      return true
    end
  end
  return false
end

def periodic_read()
  read_gxht40()
  setTimeout(periodic_read, 30000)
end

def startup_task()
  send_fhome_discovery()
  rtosDelayMs(100)
  periodic_read()
end

setChannelType(1, "Temperature_div10")
setChannelLabel(1, "Temperatura")
setChannelType(2, "Humidity")
setChannelLabel(2, "Wilgotnosc")

setTimeout(startup_task, 5000)
