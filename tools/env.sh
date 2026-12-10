# Shared settings for the helper scripts. Override any of these in your shell.
: "${XRAY_VM_DIR:=$HOME/qnx/vm}"          # directory where mkqnximage built the image
: "${XRAY_TARGET:=127.0.0.1}"
: "${XRAY_PORT:=2222}"
: "${XRAY_USER:=root}"
: "${XRAY_KEY:=$XRAY_VM_DIR/id_qnx}"        # private key whose .pub is in the target's authorized_keys
XRAY_SSH_OPTS=(-i "$XRAY_KEY" -p "$XRAY_PORT" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o BatchMode=yes -o LogLevel=ERROR)
