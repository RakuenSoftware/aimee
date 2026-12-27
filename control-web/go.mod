module github.com/RakuenSoftware/aimee/control-web

go 1.26.12

require (
	github.com/RakuenSoftware/aimee/server-go v0.0.0
	github.com/golang-jwt/jwt/v5 v5.3.0
	github.com/mattn/go-sqlite3 v1.14.42
)

replace github.com/RakuenSoftware/aimee/server-go => ../server-go
