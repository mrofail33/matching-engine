set pagination off
set confirm off
break me::OrderBook::replace
commands
  silent
  print request
  continue
end
break me::fix::execution_body
commands
  silent
  if event.type == me::EventType::Trade
    print event
  end
  continue
end
run < examples/priority.txt
