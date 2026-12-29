#pragma once

/*
  @file portcheck.h
*/

struct client;

void portcheck_read(struct client *client);

void portcheck_event(struct client *client, short events);

void portcheck_timeout(struct client *clnt);
