#!/usr/bin/env bash
# ============================================================================
#  Levanta el stack del oximetro y prepara lo que Docker necesita de antemano.
#
#  USO
#    ./levantar.sh                              arranca las cuatro piezas
#    ./levantar.sh --certificados <IP> [IP2..]  genera la CA y certificado TLS (con SAN + DNS:mosquitto)
#    ./levantar.sh --usuarios                   crea passwords.txt de Mosquitto
#    ./levantar.sh --modo antes                 activa fase ANTES (1883 sin cifrar) en Mosquitto y Node-RED
#    ./levantar.sh --modo despues               activa fase DESPUES (8883 TLS+auth+ACL) en Mosquitto y Node-RED
#    ./levantar.sh --parar                      detiene todo (conserva los datos)
#    ./levantar.sh --borrar                     detiene y BORRA los volumenes
# ============================================================================
set -euo pipefail
cd "$(dirname "$0")"

verde()  { printf '\033[32m%s\033[0m\n' "$*"; }
rojo()   { printf '\033[31m%s\033[0m\n' "$*"; }
paso()   { printf '\n\033[1m==> %s\033[0m\n' "$*"; }

# ---------------------------------------------------------------------------
# docker compose v2 o docker-compose v1
# ---------------------------------------------------------------------------
if docker compose version >/dev/null 2>&1; then DC="docker compose"
elif command -v docker-compose >/dev/null 2>&1; then DC="docker-compose"
else rojo "No encuentro Docker Compose. Instala Docker Desktop o el plugin."; exit 1; fi

# ---------------------------------------------------------------------------
# .env
# ---------------------------------------------------------------------------
if [[ ! -f .env ]]; then
  paso "No existe .env, lo creo desde la plantilla"
  cp .env.ejemplo .env
  if command -v openssl >/dev/null 2>&1; then
    TOKEN=$(openssl rand -hex 32)
    sed -i.bak "s|^INFLUX_TOKEN=.*|INFLUX_TOKEN=${TOKEN}|" .env && rm -f .env.bak
    verde "Token de InfluxDB generado automaticamente."
  fi
  rojo "Edita .env y cambia las claves antes de seguir. Luego vuelve a correr este script."
  exit 1
fi
set -a; source ./.env; set +a

# ---------------------------------------------------------------------------
# --certificados
# ---------------------------------------------------------------------------
if [[ "${1:-}" == "--certificados" ]]; then
  shift
  IP="${1:-}"
  if [[ -z "$IP" ]]; then
    rojo "Falta la IP.  Uso: ./levantar.sh --certificados 192.168.1.50 [IP_adicional]"
    echo
    echo "Averigua la tuya con:"
    echo "  Linux : ip -4 addr | grep inet"
    echo "  macOS : ipconfig getifaddr en0"
    echo "  Win   : ipconfig"
    exit 1
  fi
  paso "Generando la PKI para el broker en ${*} (incluyendo DNS:mosquitto para Node-RED)"
  mkdir -p mosquitto/certs && cd mosquitto/certs

  # La IP va como IP: (RFC 5280) y DNS: (compatibilidad mbedTLS 2.28 en arduino-esp32 2.0.x),
  # y DNS:mosquitto permite que Node-RED valide estrictamente dentro de Docker.
  SAN="DNS:mosquitto,DNS:localhost,IP:127.0.0.1"
  for extra_ip in "$@"; do
    SAN="${SAN},IP:${extra_ip},DNS:${extra_ip}"
  done

  MSYS_NO_PATHCONV=1 openssl req -new -x509 -days 365 -nodes -newkey rsa:2048 \
    -keyout ca.key -out ca.crt \
    -subj "/C=CO/ST=Valle del Cauca/L=Cali/O=USC-IoT/CN=USC-IoT-CA" 2>/dev/null
  MSYS_NO_PATHCONV=1 openssl req -new -nodes -newkey rsa:2048 \
    -keyout server.key -out server.csr \
    -subj "/C=CO/ST=Valle del Cauca/L=Cali/O=USC-IoT/CN=${IP}" 2>/dev/null
  printf 'subjectAltName = %s\nextendedKeyUsage = serverAuth\nbasicConstraints = CA:FALSE\n' "$SAN" > san.cnf
  openssl x509 -req -in server.csr -CA ca.crt -CAkey ca.key -CAcreateserial \
    -out server.crt -days 365 -sha256 -extfile san.cnf 2>/dev/null

  # Mosquitto corre como uid 1883 dentro del contenedor y tiene que poder leer
  # la clave. En un despliegue real se haria chown 1883; aqui se deja legible
  # y se documenta la diferencia.
  chmod 644 ca.crt server.crt server.key
  cd ../..

  verde "Listo. Verificacion del SAN:"
  openssl x509 -in mosquitto/certs/server.crt -noout -text | grep -A1 "Subject Alternative Name" || true
  echo
  paso "Pega ESTO en firmware/src/certs.h, entre R\"EOF( y )EOF\""
  echo "------------------------------------------------------------"
  cat mosquitto/certs/ca.crt
  echo "------------------------------------------------------------"
  exit 0
fi

# ---------------------------------------------------------------------------
# --usuarios
# ---------------------------------------------------------------------------
if [[ "${1:-}" == "--usuarios" ]]; then
  paso "Creando los tres usuarios MQTT en passwords.txt"
  : > mosquitto/config/passwords.txt
  MSYS_NO_PATHCONV=1 docker run --rm -v "$PWD/mosquitto/config:/c" eclipse-mosquitto:2 sh -c "
    mosquitto_passwd -b -H sha512-pbkdf2 /c/passwords.txt oximetro01 '${MQTT_PASS_DISPOSITIVO}'
    mosquitto_passwd -b -H sha512-pbkdf2 /c/passwords.txt dashboard  '${MQTT_PASS_DASHBOARD}'
    mosquitto_passwd -b -H sha512-pbkdf2 /c/passwords.txt atacante   '${MQTT_PASS_ATACANTE}'
  "
  chmod 644 mosquitto/config/passwords.txt
  verde "passwords.txt creado con oximetro01, dashboard y atacante."
  echo "Las claves salen de .env. La de oximetro01 va en firmware/src/config.h."
  exit 0
fi

# ---------------------------------------------------------------------------
# --modo antes | despues  (sincroniza Mosquitto y Node-RED en un comando)
# ---------------------------------------------------------------------------
if [[ "${1:-}" == "--modo" ]]; then
  MODO="${2:-}"
  if [[ "$MODO" != "antes" && "$MODO" != "despues" ]]; then
    rojo "Uso: ./levantar.sh --modo antes|despues"
    exit 1
  fi
  if [[ "$MODO" == "despues" ]]; then
    if [[ ! -s mosquitto/certs/server.crt ]]; then
      rojo "No hay certificados. Corre primero: ./levantar.sh --certificados <IP>"
      exit 1
    fi
    if [[ ! -s mosquitto/config/passwords.txt ]]; then
      rojo "No hay passwords.txt. Corre primero: ./levantar.sh --usuarios"
      exit 1
    fi
    paso "Cambiando stack a fase DESPUES (8883 TLS + auth + ACL en Mosquitto y Node-RED)"
    sed -i.bak "s|^MOSQUITTO_CONF=.*|MOSQUITTO_CONF=mosquitto-segura.conf|" .env
    sed -i.bak "s|^MQTT_PORT=.*|MQTT_PORT=8883|" .env
    sed -i.bak "s|^MQTT_USER_NODERED=.*|MQTT_USER_NODERED=dashboard|" .env
    sed -i.bak "s|^MQTT_PASS_NODERED=.*|MQTT_PASS_NODERED=${MQTT_PASS_DASHBOARD}|" .env
    rm -f .env.bak
    python3 -c "import json; p='nodered/data/flows.json'; d=json.load(open(p,encoding='utf-8')); [n.update({'usetls':True}) for n in d if n.get('id')=='ox0010']; json.dump(d,open(p,'w',encoding='utf-8'),indent=4)"
  else
    paso "Cambiando stack a fase ANTES (1883 abierto sin cifrar en Mosquitto y Node-RED)"
    sed -i.bak "s|^MOSQUITTO_CONF=.*|MOSQUITTO_CONF=mosquitto.conf|" .env
    sed -i.bak "s|^MQTT_PORT=.*|MQTT_PORT=1883|" .env
    sed -i.bak "s|^MQTT_USER_NODERED=.*|MQTT_USER_NODERED=|" .env
    sed -i.bak "s|^MQTT_PASS_NODERED=.*|MQTT_PASS_NODERED=|" .env
    rm -f .env.bak
    python3 -c "import json; p='nodered/data/flows.json'; d=json.load(open(p,encoding='utf-8')); [n.update({'usetls':False}) for n in d if n.get('id')=='ox0010']; json.dump(d,open(p,'w',encoding='utf-8'),indent=4)"
  fi
  $DC up -d --force-recreate mosquitto nodered
  verde "Modo '${MODO}' aplicado. Corre ./verificar.sh para comprobar."
  exit 0
fi

# ---------------------------------------------------------------------------
# --parar / --borrar
# ---------------------------------------------------------------------------
if [[ "${1:-}" == "--parar"  ]]; then $DC down; verde "Detenido. Los datos siguen ahi."; exit 0; fi
if [[ "${1:-}" == "--borrar" ]]; then
  rojo "Esto BORRA los datos de InfluxDB y los dashboards guardados a mano."
  read -r -p "Escribe BORRAR para confirmar: " r
  [[ "$r" == "BORRAR" ]] && $DC down -v && verde "Volumenes eliminados." || echo "Cancelado."
  exit 0
fi

# ---------------------------------------------------------------------------
# Arranque normal
# ---------------------------------------------------------------------------
paso "Preparando lo que Docker necesita que exista de antemano"
# Si se monta un archivo que no existe, Docker crea un DIRECTORIO con ese
# nombre y el contenedor falla con un error que no dice nada util.
mkdir -p mosquitto/certs mosquitto/config nodered/data grafana/dashboards
touch mosquitto/config/passwords.txt
for f in ca.crt server.crt server.key; do touch "mosquitto/certs/$f"; done
# Node-RED corre como uid 1000 y necesita escribir en su carpeta de datos.
chmod -R a+rwX nodered/data 2>/dev/null || true

if [[ "${MOSQUITTO_CONF:-mosquitto.conf}" == "mosquitto-segura.conf" ]]; then
  if [[ ! -s mosquitto/certs/server.crt ]]; then
    rojo "MOSQUITTO_CONF apunta a la configuracion segura pero no hay certificados."
    echo "Corre primero:  ./levantar.sh --certificados <IP-de-tu-PC>"
    exit 1
  fi
  if [[ ! -s mosquitto/config/passwords.txt ]]; then
    rojo "Falta passwords.txt.  Corre:  ./levantar.sh --usuarios"
    exit 1
  fi
fi

paso "Construyendo la imagen de Node-RED (la primera vez tarda unos minutos)"
$DC build nodered

paso "Levantando el stack"
$DC up -d

echo
verde "Arriba. Dale unos 20 segundos a InfluxDB para inicializarse y corre ./verificar.sh"
echo
IP_LAN=$(hostname -I 2>/dev/null | awk '{print $1}' || ipconfig getifaddr en0 2>/dev/null || echo "TU-IP")
cat <<TXT
  Grafana    http://localhost:3000     usuario ${GRAFANA_USER}
  Node-RED   http://localhost:1880     dashboard en /dashboard
  InfluxDB   http://localhost:8086     usuario ${INFLUX_USER}
  Mosquitto  ${IP_LAN}:1883

  En firmware/src/config.h el ESP32 debe apuntar a:
      #define MQTT_BROKER  "${IP_LAN}"
  No uses "localhost": desde el ESP32, localhost es el propio ESP32.
TXT
