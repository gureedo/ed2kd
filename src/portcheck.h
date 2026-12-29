#pragma once

/*
  @file portcheck.h
*/

struct client;

void portcheck_read(struct client *clnt);

void portcheck_event(struct client *clnt, short events);

void portcheck_timeout(struct client *clnt);
