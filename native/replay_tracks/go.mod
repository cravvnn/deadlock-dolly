module dolly/replay_tracks

go 1.25.0

require (
	dolly/replay_server v0.0.0
	github.com/paralin/s2replay v0.0.0-20261124225359-2e5b6cb6f1ce
)

require (
	github.com/aperturerobotics/json-iterator-lite v1.0.0 // indirect
	github.com/aperturerobotics/protobuf-go-lite v0.14.0 // indirect
	github.com/klauspost/compress v1.20.2 // indirect
	golang.org/x/mod v0.29.0 // indirect
)

replace dolly/replay_server => ../replay_server
