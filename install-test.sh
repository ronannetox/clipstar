systemctl stop --user clipstar.service
rm ~/.local/bin/clipstar
cp build/clipstar ~/.local/bin/
systemctl start --user clipstar.service
