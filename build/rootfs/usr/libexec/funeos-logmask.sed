s/[0-9A-Fa-f][0-9A-Fa-f]\(:[0-9A-Fa-f][0-9A-Fa-f]\)\{5\}/xx:xx:xx:xx:xx:xx/g
s/xx:xx:xx:xx:[0-9A-Fa-f][0-9A-Fa-f]:[0-9A-Fa-f][0-9A-Fa-f]/xx:xx:xx:xx:xx:xx/g
s/[0-9A-Fa-f][0-9A-Fa-f]\(_[0-9A-Fa-f][0-9A-Fa-f]\)\{5\}/xx_xx_xx_xx_xx_xx/g
s/xx_xx_xx_xx_[0-9A-Fa-f][0-9A-Fa-f]_[0-9A-Fa-f][0-9A-Fa-f]/xx_xx_xx_xx_xx_xx/g
s/phone:[0-9A-Fa-fx]\{8\}[0-9A-Fa-f]\{4\}/phone:xxxxxxxxxxxx/g
s/eq-ear\/[0-9A-Fa-fx]\{8\}[0-9A-Fa-f]\{4\}/eq-ear\/xxxxxxxxxxxx/g
s/\([Ss][Ss][Ii][Dd] "\).*"/\1xx"/
s/\(ssid <\).*>/\1xx>/
s/\(SSID is \).*/\1xx/
s/\(SSID \).*\( idx [0-9]* rssi thresh\)/\1xx\2/
s/\(SSID :\).*\(  Channel :\)/\1xx\2/
s/\(SSID=\).*\(, length=\)/\1xx\2/
s/\(ssid - \).*\( bssid \)/\1xx\2/
s/\(AVRCP: failed to create uinput for \).*\(: [^:]*\)$/\1xx\2/
s/\(SSID '\).*'/\1xx'/
s/\(SSID='\).*'/\1xx'/
s/\(ssid="\).*"/\1xx"/
s/\(Invalid passphrase length [0-9]* (expected: 8\.\.63) '\).*/\1xx'./
s/\(Invalid PSK '\).*/\1xx'./
s/\(failed to parse [^ ]* '\).*/\1xx'./
s/\(Invalid SSID line '\).*/\1xx'./
s/\(invalid quotation '\).*/\1xx'./
s/\(Invalid configuration line '\).*/\1xx'./
s/\(needed for SSID \).*/\1xx/
s/^\(Name=\).*/\1xx/
s/^\(Key=\).*/\1xx/
s/\(psk=\).*/\1xx/
s/\(settings devName \).*/\1xx/
s/\(web [a-z0-9 ]*from \)[0-9]*\.[0-9]*\.[0-9]*\.[0-9]*/\1xx/
s/\(serialno=\)[^ ]*/\1xx/g
s/\(SerialNumber: *\).*/\1xx/
