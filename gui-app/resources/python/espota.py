#!/usr/bin/env python
#
# Original espota.py by Ivan Grokhotkov:
# https://gist.github.com/igrr/d35ab8446922179dc58c
#
# Modified since 2015-09-18 from Pascal Gollor (https://github.com/pgollor)
# Modified since 2015-11-09 from Hristo Gochkov (https://github.com/me-no-dev)
# Modified since 2016-01-03 from Matthew O'Gorman (https://githumb.com/mogorman)
# Modified since 2018-11-22 from Chiara Ruggeri (support@meteca.org)
#
# This script will push an OTA update to the ESP
# use it like: python espota.py -i <ESP_IP_address> -I <Host_IP_address> -p <ESP_port> -P <Host_port> [-a password] -f <sketch.bin>
# Or to upload SPIFFS image:
# python espota.py -i <ESP_IP_address> -I <Host_IP_address> -p <ESP_port> -P <HOST_port> [-a password] -s -f <spiffs.bin>
# Or to upload firmware on a companion chip connected to ESP:
# python espota.py -i <ESP_IP_address> -I <Host_IP_address> -p <ESP_port> -P <HOST_port> [-a password] -c -f <spiffs.bin>
#
# Changes
# 2015-09-18:
# - Add option parser.
# - Add logging.
# - Send command to controller to differ between flashing and transmitting SPIFFS image.
#
# Changes
# 2015-11-09:
# - Added digest authentication
# - Enhanced error tracking and reporting
#
# Changes
# 2016-01-03:
# - Added more options to parser.
#
# Changes
# 2018-11-22:
# - Added option to flash companion chip from esp
#

from __future__ import print_function
import socket
import sys
import os
import optparse
import logging
import hashlib
import ipaddress
import secrets
import time

# Commands
FLASH = 0
SPIFFS = 100
AUTH = 200
COMPANION = 300
PROGRESS = False
# update_progress() : Displays or updates a console progress bar
## Accepts a float between 0 and 1. Any int will be converted to a float.
## A value under 0 represents a 'halt'.
## A value at 1 or bigger represents 100%
def update_progress(progress):
  if (PROGRESS):
    barLength = 60 # Modify this to change the length of the progress bar
    status = ""
    if isinstance(progress, int):
      progress = float(progress)
    if not isinstance(progress, float):
      progress = 0
      status = "error: progress var must be float\r\n"
    if progress < 0:
      progress = 0
      status = "Halt...\r\n"
    if progress >= 1:
      progress = 1
      status = "Done...\r\n"
    block = int(round(barLength*progress))
    text = "\rUploading: [{0}] {1}% {2}".format( "="*block + " "*(barLength-block), int(progress*100), status)
    sys.stderr.write(text)
    sys.stderr.flush()
  else:
    sys.stderr.write('.')
    sys.stderr.flush()

def serve(remoteAddr, localAddr, remotePort, localPort, password, filename, command = FLASH):
  try:
    remote_ip = str(ipaddress.IPv4Address(remoteAddr))
  except ValueError:
    logging.error("Invalid ESP IPv4 address: %s", remoteAddr)
    return 1

  if localAddr and localAddr != "0.0.0.0":
    try:
      localAddr = str(ipaddress.IPv4Address(localAddr))
    except ValueError:
      logging.error("Invalid host IPv4 address: %s", localAddr)
      return 1

  if not (1 <= int(remotePort) <= 65535) or not (1 <= int(localPort) <= 65535):
    logging.error("Invalid OTA port")
    return 1

  if not os.path.isfile(filename):
    logging.error("Image file not found: %s", filename)
    return 1

  content_size = os.path.getsize(filename)
  if content_size <= 0:
    logging.error("Image file is empty: %s", filename)
    return 1

  # Create a TCP/IP socket
  sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
  # Listen on ALL interfaces (0.0.0.0) so the ESP's connect-back is accepted regardless of which
  # interface/IP Windows steers it to on a multi-homed PC. The peer IP is strictly verified against
  # remote_ip after accept() below so unrelated LAN hosts cannot hijack the transfer.
  server_address = ('', localPort)
  logging.info('Starting on %s:%s (accepting verified peer %s)', str(localAddr), str(localPort), remote_ip)
  try:
    sock.bind(server_address)
    sock.listen(1)
  except Exception:
    logging.error("Listen Failed")
    sock.close()
    return 1

  md5_hasher = hashlib.md5()
  with open(filename, 'rb') as f:
    for block in iter(lambda: f.read(65536), b''):
      md5_hasher.update(block)
  file_md5 = md5_hasher.hexdigest()
  logging.info('Upload size: %d', content_size)
  message = '%d %d %d %s\n' % (command, localPort, content_size, file_md5)

  # Wait for a connection
  inv_trys = 0
  data = ''
  sock2 = None
  msg = 'Sending invitation to %s ' % (remote_ip)
  sys.stderr.write(msg)
  sys.stderr.flush()
  while (inv_trys < 10):
    inv_trys += 1
    sock2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    # Multi-homed fix: bind the invitation socket to the host IP so its SOURCE address is the
    # robot-network IP. The ESP connects back to the invitation's source IP; on a PC with two
    # Wi-Fi adapters Windows may otherwise source it from the other adapter, and the robot then
    # tries to reach an unreachable IP -> "No response from device".
    if localAddr:
      try:
        sock2.bind((localAddr, 0))
      except Exception:
        pass
    remote_address = (remote_ip, int(remotePort))
    try:
      sent = sock2.sendto(message.encode(), remote_address)
    except Exception:
      sys.stderr.write('failed\n')
      sys.stderr.flush()
      sock2.close()
      sock.close()
      logging.error('Host %s Not Found', remote_ip)
      return 1
    sock2.settimeout(TIMEOUT)
    try:
      data = sock2.recv(37).decode(errors='replace')
      break
    except Exception:
      sys.stderr.write('.')
      sys.stderr.flush()
      sock2.close()
      sock2 = None
  sys.stderr.write('\n')
  sys.stderr.flush()
  if sock2 is None:
    logging.error('No response from the ESP')
    sock.close()
    return 1
  if "OK" not in data:
    if (data.startswith('AUTH')):
      parts = data.split()
      if len(parts) < 2:
        logging.error('Malformed AUTH challenge from device')
        sock2.close()
        sock.close()
        return 1
      nonce = parts[1]
      cnonce = secrets.token_hex(16)
      passmd5 = hashlib.md5(password.encode()).hexdigest()
      result_text = '%s:%s:%s' % (passmd5, nonce, cnonce)
      result = hashlib.md5(result_text.encode()).hexdigest()
      sys.stderr.write('Authenticating...')
      sys.stderr.flush()
      message = '%d %s %s\n' % (AUTH, cnonce, result)
      sock2.sendto(message.encode(), remote_address)
      sock2.settimeout(10)
      try:
        data = sock2.recv(32).decode(errors='replace')
      except Exception:
        sys.stderr.write('FAIL\n')
        logging.error('No Answer to our Authentication')
        sock2.close()
        sock.close()
        return 1
      if (data != "OK"):
        sys.stderr.write('FAIL\n')
        logging.error('%s', data)
        sock2.close()
        sock.close()
        return 1
      sys.stderr.write('OK\n')
    else:
      logging.error('Bad Answer: %s', data)
      sock2.close()
      sock.close()
      return 1
  sock2.close()

  logging.info('Waiting for device...')
  connection = None
  deadline = time.monotonic() + 30.0
  try:
    while True:
      remaining = deadline - time.monotonic()
      if remaining <= 0:
        raise socket.timeout()
      sock.settimeout(remaining)
      candidate, client_address = sock.accept()
      if client_address[0] != remote_ip:
        logging.warning('Rejected unexpected OTA TCP peer %s (expected %s)', client_address[0], remote_ip)
        candidate.close()
        continue
      connection = candidate
      break
    sock.settimeout(None)
    connection.settimeout(None)
  except Exception:
    logging.error('No response from device')
    sock.close()
    return 1
  f = None
  try:
    f = open(filename, "rb")
    if (PROGRESS):
      update_progress(0)
    else:
      sys.stderr.write('Uploading')
      sys.stderr.flush()
    offset = 0
    lastResponseContainedOK = False
    while True:
      chunk = f.read(1024)
      if not chunk:
        break
      offset += len(chunk)
      update_progress(offset / float(content_size))
      connection.settimeout(10)
      try:
        connection.sendall(chunk)
        res = connection.recv(10)
        lastResponseContainedOK = 'OK' in res.decode(errors='replace')
      except Exception:
        sys.stderr.write('\n')
        logging.error('Error Uploading')
        return 1

    if lastResponseContainedOK:
      logging.info('Success')
      return 0

    sys.stderr.write('\n')
    logging.info('Waiting for result...')

    try:
      count = 0
      while True:
        count = count + 1
        connection.settimeout(60)
        data = connection.recv(32).decode(errors='replace')
        logging.info('Result: %s', data)

        if data.find("OK") >= 0:
            data = "OK"

        if data == "OK":
          sys.stderr.write('Success')
          sys.stderr.flush()
          logging.info('Success')
          return 0
        if count == 5:
          logging.error('Error response from device')
          return 1

    except Exception:
      logging.error('No Result!')
      return 1

  finally:
    if connection is not None:
      connection.close()
    if f is not None:
      f.close()
    sock.close()
# end serve


def parser(unparsed_args):
  parser = optparse.OptionParser(
    usage = "%prog [options]",
    description = "Transmit image over the air to the esp32 module with OTA support."
  )

  # destination ip and port
  group = optparse.OptionGroup(parser, "Destination")
  group.add_option("-i", "--ip",
    dest = "esp_ip",
    action = "store",
    help = "ESP32 IP Address.",
    default = False
  )
  group.add_option("-I", "--host_ip",
    dest = "host_ip",
    action = "store",
    help = "Host IP Address.",
    default = "0.0.0.0"
  )
  group.add_option("-p", "--port",
    dest = "esp_port",
    type = "int",
    help = "ESP32 ota Port. Default 3232",
    default = 3232
  )
  group.add_option("-P", "--host_port",
    dest = "host_port",
    type = "int",
    help = "Host server ota Port. Default random 10000-60000",
    default = secrets.randbelow(50001) + 10000
  )
  parser.add_option_group(group)

  # auth
  group = optparse.OptionGroup(parser, "Authentication")
  group.add_option("-a", "--auth",
    dest = "auth",
    help = "Set authentication password.",
    action = "store",
    default = ""
  )
  parser.add_option_group(group)

  # image
  group = optparse.OptionGroup(parser, "Image")
  group.add_option("-f", "--file",
    dest = "image",
    help = "Image file.",
    metavar="FILE",
    default = None
  )
  group.add_option("-s", "--spiffs",
    dest = "spiffs",
    action = "store_true",
    help = "Use this option to transmit a SPIFFS image and do not flash the module.",
    default = False
  )
  group.add_option("-c", "--companion",
    dest = "companion",
    action = "store_true",
    help = "Use this option to flash a companion module connected to the module.",
    default = False
  )
  parser.add_option_group(group)

  # output group
  group = optparse.OptionGroup(parser, "Output")
  group.add_option("-d", "--debug",
    dest = "debug",
    help = "Show debug output. And override loglevel with debug.",
    action = "store_true",
    default = False
  )
  group.add_option("-r", "--progress",
    dest = "progress",
    help = "Show progress output. Does not work for ArduinoIDE",
    action = "store_true",
    default = False
  )
  group.add_option("-t", "--timeout",
    dest = "timeout",
    type = "int",
    help = "Timeout to wait for the ESP32 to accept invitation",
    default = 10
  )
  parser.add_option_group(group)

  (options, args) = parser.parse_args(unparsed_args)

  return options
# end parser


def main(args):
  options = parser(args)
  loglevel = logging.WARNING
  if (options.debug):
    loglevel = logging.DEBUG

  logging.basicConfig(level = loglevel, format = '%(asctime)-8s [%(levelname)s]: %(message)s', datefmt = '%H:%M:%S')
  safe_opts = dict(vars(options))
  if safe_opts.get('auth'):
    safe_opts['auth'] = '[REDACTED]'
  logging.debug("Options: %s", str(safe_opts))

  # check options
  global PROGRESS
  PROGRESS = options.progress

  global TIMEOUT
  TIMEOUT = options.timeout
  
  if (not options.esp_ip or not options.image):
    logging.critical("Not enough arguments.")
    return 1

  command = FLASH
  if (options.spiffs):
    command = SPIFFS
  elif (options.companion):
    command = COMPANION

  return serve(options.esp_ip, options.host_ip, options.esp_port, options.host_port, options.auth, options.image, command)
# end main


if __name__ == '__main__':
  sys.exit(main(sys.argv))
